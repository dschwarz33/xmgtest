# Dashboard

## Home

Die vier Kacheln zeigen Temperatur, Taktrate, Leistungsaufnahme, Arbeitsspeicher und Netzwerkverkehr. Die Kurven umfassen jeweils 30 Sekunden. Ein Strich kennzeichnet einen fehlenden oder inzwischen veralteten Messwert.

Die Laufwerksübersicht zeigt die Belegung pro Dateisystem. Der grüne Pfeil am USB-Stick hängt die ausgewählte Partition ein. Der Ordner öffnet sie in der Dateiverwaltung. Zum Auswerfen zuerst offene Dateien schließen, auf das Auswurfsymbol klicken und die Rückmeldung abwarten. Bei mehreren Partitionen kann ein Laufwerk weiter in Gebrauch sein.

## Prozesse

![Prozessliste mit aufgeklappter Firefox-Gruppe und simulierten Werten](Processes.png)

1. Über **Name oder PID suchen** die Liste eingrenzen. Sie enthält eigene Prozesse. Linux kann Namen kürzen. Mehrere unabhängige Programme können dadurch denselben Namen haben.
2. Auf einen Gruppennamen klicken oder mit den Pfeiltasten nach rechts und links auf- und zuklappen. Die Kopfzeile zeigt die Summe, darunter stehen die einzelnen PIDs. Ein Klick auf eine Spaltenüberschrift sortiert die Liste.
3. Eine Einzelzeile auswählen und über das Rechtsklick-Menü oder den Button **Prozess beenden** wählen. Auch **Entf** öffnet die Rückfrage. Auf der Gruppenzeile heißt der Button **Gruppe beenden**. Im Bestätigungsdialog stehen die betroffenen PIDs unter den Details. Ungespeicherte Daten können verloren gehen.

Die Auswahl folgt den Prozessidentitäten auch beim Sortieren. Ändert sich die Gruppe vor der Bestätigung, verfällt die Auswahl. Unmittelbar vor dem Signal prüft die App Benutzer, PID, Namen und Startzeit erneut. Sie sendet `SIGTERM` über ein Linux-`pidfd`. Bleibt ein Programm aktiv, meldet sie das offene Ergebnis. Es gibt keine automatische Eskalation. Die App selbst und wichtige Teile der Desktop-Sitzung sind geschützt.

Die CPU-Werte beziehen sich auf alle online verfügbaren logischen CPUs. Gemeinsam belegte Speicherseiten können bei der RSS-Summe mehrfach zählen. Download und Upload umfassen eindeutig zugeordnete TCP-Verbindungen über zwei aufeinanderfolgende Messungen. Fehlen verlässliche Werte, bleibt auch die jeweilige Summe offen.

## Update

![Updatebereich mit App-Prüfung und Link zur Fedora-Verwaltung](Update.png)

**Jetzt prüfen** liest die freigegebenen Versionszweige von [dschwarz33/xmgtest](https://github.com/dschwarz33/xmgtest). Optional prüft die App bei jedem regulären Start. Die Option ist anfangs ausgeschaltet. Die Prüfung benötigt Git, Python 3 und eine Internetverbindung. Sie sendet keine Messdaten oder Prozesslisten.

1. Bei einer neueren Version **Update vorbereiten** wählen und die Quelle prüfen. In den Details steht der vollständige Commit. Den Build nur bei Vertrauen in diese Quelle bestätigen. Die App führt die Projektdateien mit deinen Benutzerrechten aus. Dafür gelten dieselben [Voraussetzungen wie beim ersten Build](../README.md).
2. Die App lädt den bestätigten Stand, baut ihn in einem privaten temporären Verzeichnis und prüft die Version der neuen Konsole. Die Anzeige nennt Phase, Baufortschritt, verstrichene Zeit und Alter der letzten Meldung. **Abbrechen** verwirft die Vorbereitung.
3. **Beenden und installieren** durchläuft das normale Beenden mit den Rückfragen zu offenen Daten. Bei einer unbestätigten Rückgabe der Steuerung unterbleibt die Installation. Anschließend die App neu öffnen. Einfaches Verbergen im Infobereich startet keine Installation.

Der Updater unterstützt die Benutzerinstallation unter `~/.local`. Er ersetzt die drei Programme, den Menüeintrag, das Symbol und die Dienstdatei. Benutzereinstellungen und Kernelmodule bleiben erhalten. Die Version der installierten Konsole muss vor und nach der Vorbereitung zur laufenden App passen. Bei einem Fehler beim Ersetzen versucht der Helfer, die vorherigen Dateien wiederherzustellen. Ein Stromausfall kann eine manuelle Neuinstallation erfordern.

**Fedora-Updates in szAV öffnen** führt im Browser direkt zur lokalen [Updateverwaltung von szAV](http://127.0.0.1:8440/#updates). Der lokale szAV-Dienst muss laufen. Auswahl, Freigabe und Fortschritt der Systemupdates bleiben dort. Der Link selbst startet kein Systemupdate.
