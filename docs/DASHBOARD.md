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

## Gamer Modus

**Übersicht** bietet drei Kacheln für **Gamer**, **Ausgeglichen** und **Energiesparen**. Alle Einstellungen gelten für das lokale Benutzerkonto. **Einrichten** öffnet die Auswahl für Energie, Notebook-Lüfter, OASIS, Netzwerk und Anwendungen. Auf schmalen Bildschirmen stehen **Profile** und **Anwendungen** in zwei Reitern. **Speichern** ändert das Profil. Mit **Aktivieren** prüfst du die vorgesehenen Aktionen und gibst sie frei. **Modus beenden** gibt temporäre Anforderungen zurück.

**Automatisch wechseln** zeigt jede Regel in einer Zeile. So richtest du dein Spiel ein.

1. Klicke in der Zeile **Gamer** auf die App-Auswahl. Suche dein Spiel und klicke auf seinen Namen. Bei einem geschlossenen Spiel gib den genauen Dateinamen ein und wähle **Hinzufügen**.
2. Prüfe mit **Nur ausgewählte**, welche Apps den Modus auslösen. Eine laufende App reicht. Soll der Modus nach dem Spiel enden, entferne den Haken bei **steam**, wenn Steam im Hintergrund weiterläuft.
3. Wähle unter **Danach** zum Beispiel **Energiesparen** und speichere. Die Auswahl gilt für alle Apps dieser Zeile. Eine App kann nur zu einer Zeile gehören. Beim Speichern wird sie gegebenenfalls aus der bisherigen Zeile verschoben.
4. Wähle **Regeln testen**, prüfe die Vorschau und bestätige anschließend **Automatik einschalten**.

**Standard** bestimmt den Modus beim Start ohne passende App. Bisherige Profile verwenden ihn auch für die Rückkehr. Wählst du als Rückkehr einen festen Modus, bleibt er unabhängig von späteren Änderungen am Standard.

Etwa alle drei Sekunden prüft die App die laufenden Programme deines Kontos. Die erste passende Zeile gewinnt. Gamer hat Vorrang vor Ausgeglichen und danach kommt Energiesparen. Läuft nach Spielende noch eine App aus einer anderen Zeile, gilt deren Regel. Erst nach zwei vollständigen Prüfungen ohne Treffer wechselt die Automatik zum Rückkehrmodus der letzten passenden Zeile. Er bleibt aktiv, bis wieder eine App passt oder du die Automatik ausschaltest.

Mit **Regeln testen** siehst du bei ausgeschalteter Automatik und beendetem Modus, was jetzt passieren würde. Der Test liest einmal die laufenden Anwendungen. Er nennt die auslösende App und zeigt auch Treffer in nachrangigen Modi an. Ohne passende App erscheint der gewählte Standard. Du kannst den Test nach einer Änderung wiederholen. Er speichert nichts und schaltet kein Profil um.

**Automatik einschalten** zeigt alle drei Profile zur Bestätigung. Sie kann ab dem nächsten Programmstart auch im Infobereich aktiv werden. Zum Bearbeiten zuerst die Automatik ausschalten. Bei ausbleibender Bestätigung einer Übernahme den Status in der Übersicht prüfen. Die lokale Profildatei ist `~/.config/KeyTempControl/modes.json`. Bisherige Anwendungsprofile bleiben erhalten und sind über **Bisherige Profile** erreichbar, sofern vorhanden.

Beim Wechsel von 0.26.0 wird aus der Kachel Performance die Kachel Energiesparen. Das bisherige Standardprofil der Kachel wechselt zu Energiesparen. Eigene Profilzuweisungen und die Performance-Vorlage im Energie-Editor bleiben erhalten. Wenn das neue Standardprofil oder die neue Priorität eine bestehende Automatik verändern könnte, schalte sie nach der Prüfung erneut ein.

**OASIS-Kühlprofil** bietet bei zugeordnetem Gerät Ausgeglichen, Leise, Früh kühlen und eine Kopie der eigenen Kurven aus dem OASIS-Editor an. Die Kopie bleibt bei späteren Änderungen am Entwurf unverändert. **Unverändert** überlässt eine manuell gestartete Regelung dem OASIS-Reiter. Die Bestätigung zum Aktivieren zeigt Gerät und Kurvenwerte. Die Freigabe zur Automatik gilt auch nach einem Neustart.

Ein Modus startet die OASIS-Kurve nur bei passender Zuordnung, bestehender Verbindung, bestätigtem normalen Durchfluss und frischen CPU- und GPU-Temperaturen. Die Steuerung prüft den Durchfluss vor dem ersten Stellbefehl erneut. Bei fehlender Freigabe oder fehlenden Messwerten kann der übrige Modus mit inaktiver OASIS-Kurve laufen. Ein Wechsel beendet nur die vom Modus übernommene Regelung. Die letzten Vorgaben können am Gerät aktiv bleiben. Den manuellen Pumpenstart bietet ausschließlich der OASIS-Reiter an.

### Kühlung

1. **Gamer Modus → Kühlung** zeigt die Vorschau direkt, auch wenn das Mainboard regelt. Die Drehzahlverläufe stehen darunter. Wähle eine Vorlage oder ein gespeichertes Kühlprofil und dann Lüfter 1 oder 2.
2. Ziehe die markierten Punkte senkrecht. Mindestwerte und Nachbarpunkte begrenzen die Bewegung. Bei 85 °C bleiben beide Lüfter auf 100 %. **Rückgängig** nimmt einen ganzen Ziehvorgang zurück.
3. Gib einen Namen ein und wähle **Kühlprofil speichern**. Das Profil steht jetzt in den drei Kacheln zur Auswahl. **Als Basis übernehmen** bleibt die getrennte Auswahl für Konsole und Anmeldefreigabe.
4. Neben jedem Lüfter steht die gemessene Drehzahl in U/min. **Kurve** zeigt die Vorschau. Bei Programmsteuerung zeigt **Bestätigt** die vom Treiber zurückgemeldete Vorgabe, die etwa beim Anlaufen von der Kurve abweichen kann. Fehlende Drehzahlen oder unbestätigte Vorgaben werden getrennt angezeigt.
5. Erst **Programm starten …** mit Bestätigung oder ein ausdrücklich freigegebener Modus mit Kühlprofil übernimmt die Lüfter. **Mainboard** fordert die Rückgabe an. Auf die Rückmeldung der Steuerung achten.

### Energie

Die drei Leistungskacheln zeigen aktuelle Wattwerte und den Verlauf der letzten 30 Sekunden. **CPU + GPU** addiert nur zwei gültige Werte aus demselben Messpunkt. Auch der Spitzenwert basiert auf diesen Summen. Display und weitere Verbraucher sind darin nicht enthalten. Ein Strich kennzeichnet fehlende Messwerte.

Unter **Energie → XMG-Energieprofile** zeigt die Auswahl das Fedora-Profil, die AMD-Zuordnung, den NVIDIA-PowerMizer-Modus und die zugeordneten Modi. Die Vorschau lässt die aktiven Systemeinstellungen unverändert. **Neu …** legt ein Profil an. **Bearbeiten …** ändert das gewählte Profil. Über **Kopieren …** speicherst du eine Variante unter eigenem Namen. **Löschen …** ist nur für eigene Profile ohne Zuordnung verfügbar und fragt vor dem Entfernen nach. Zum Bearbeiten zuerst den aktiven Modus, die Automatik oder den Messlauf beenden. Profile ordnest du unter **Übersicht → Einrichten** zu.

**Profile bearbeiten …** und **Profilprüfung …** öffnen die Fedora-Werkzeuge. **In Diagnose ansehen** zeigt aktuelle AMD- und NVIDIA-Signale unter **Diagnose → System**. Fehlende Messwerte bleiben als unbekannt gekennzeichnet.

- Fedora steuert die AMD-Einstellungen über die örtliche TuneD-Zuordnung. Du kannst dieser Zuordnung folgen oder das konkrete Profilpaar für Netz und Akku festlegen. Vor dem Start prüft die App eine feste Zuordnung. Die Systemdateien bleiben unverändert.
- Leistung und Energiesparen unterstützen temporäre Anforderungen. Für den Modus mit dem Profil Ausgeglichen muss das Fedora-Grundprofil bereits Ausgeglichen sein. Eine manuelle Auswahl im Fedora-Widget bleibt nach dem Beenden bestehen.
- Bei NVIDIA bleibt die Voreinstellung **Unverändert**. Eine Umstellung setzt einen erreichbaren Treiber mit NV-CONTROL voraus. Die App prüft vor der Rückgabe, ob der zuvor gesetzte Wert noch aktiv ist.

### Netzwerk

**Aktuelles WLAN beibehalten** überwacht die bestehende Verbindung. Ein- und Ausschalten senden dabei keinen Profilwechsel an NetworkManager. Das gilt auch für bisherige Freigaben aus 0.25.0. Nur die ausdrückliche Auswahl eines anderen gespeicherten Profils erlaubt einen Wechsel, der die Verbindung unterbrechen kann. Die Router-Messung und die optionale Scanregel sind getrennte Einstellungen. Der Netzwerk-Reiter zeigt Latenz, WLAN-Scans, Spitzen und Ereignisse.

Die Kacheln zeigen Download und Upload mit dem Spitzenwert der letzten 30 Sekunden. Bei WLAN siehst du die gemeldete Signalqualität, Frequenz und Verbindungsrate, sofern verfügbar. Diese Anzeige löst keinen Router-Test und keine WLAN-Suche aus.

**Router live messen** prüft bei geöffnetem Reiter den lokalen Router. Der Verlauf zeigt die letzten 30 Sekunden. Für die letzten 60 Sekunden siehst du außerdem die pünktlichen Antworten, den Median und die mittlere Schwankung zwischen aufeinanderfolgenden Antworten. Diese Messung sagt nichts über die Laufzeit bis zum Spielserver aus.

Die Vorschau speichert Ereignisse nur im Arbeitsspeicher. Wenn du den Reiter verlässt, die Verbindung wechselt oder ein Profil die Steuerung übernimmt, endet der Test. Ein neuer Test erfordert einen Klick. Bei aktivem Netzwerkprofil gelten dessen eigene Messoptionen.

Ein Strich kennzeichnet fehlende Daten. Null bedeutet, dass im beobachteten Zeitraum kein entsprechendes Ereignis gemeldet wurde. **Nahe am Scanende** zählt jede Router-Spitze über 20 ms höchstens einmal, wenn sie bis zu eine Sekunde vor oder nach einem beobachteten WLAN-Scanende liegt. Der zeitliche Abstand allein belegt keine Ursache.

## Update

![Updatebereich mit App-Prüfung und Link zur Fedora-Verwaltung](Update.png)

**Jetzt prüfen** liest die freigegebenen Versionszweige von [dschwarz33/xmgtest](https://github.com/dschwarz33/xmgtest). Optional prüft die App bei jedem regulären Start. Die Option ist anfangs ausgeschaltet. Die Prüfung benötigt Git, Python 3 und eine Internetverbindung. Sie sendet keine Messdaten oder Prozesslisten.

1. Ohne neueres Update zeigt **Versionsverlauf** auch die Änderungen der vorherigen Versionen. Bei einer neueren Version stehen die Änderungen unter der Schaltfläche **Update installieren**. Prüfe Quelle und Version. In den Details steht der vollständige Commit. Den Build nur bei Vertrauen in diese Quelle bestätigen. Die App führt die Projektdateien mit deinen Benutzerrechten aus. Dafür gelten dieselben [Voraussetzungen wie beim ersten Build](../README.md).
2. Nach **Ja, installieren** lädt das Updater-Fenster den bestätigten Stand, kompiliert ihn in einem privaten temporären Verzeichnis und prüft die Version der neuen Konsole. Die Anzeige nennt Phase, Baufortschritt, verstrichene Zeit und Alter der letzten Meldung. **Abbrechen** verwirft die Vorbereitung.
3. Der Updater wartet auf laufende Vorgänge. Beim Beenden bleiben Rückfragen zu offenen Daten erhalten. Eine unbestätigte Rückgabe der Steuerung verhindert die Installation. Bei erfolgreicher Rückgabe ersetzt der Updater die Dateien, prüft die installierte Version und öffnet die App wieder.

**Wechsel von 0.25.0 oder 0.26.0** läuft noch mit der bisherigen Bedienung über **Update vorbereiten** und **Beenden und installieren**. Öffne XMG Thermik danach erneut. Der automatische Ablauf ist ab der installierten 0.27.0 verfügbar.

Der Updater unterstützt die Benutzerinstallation unter `~/.local`. Er ersetzt die drei Programme, den Menüeintrag, das Symbol und die Dienstdatei. Benutzereinstellungen und Kernelmodule bleiben erhalten. Die Version der installierten Konsole muss vor und nach der Vorbereitung zur laufenden App passen. Bei einem Fehler beim Ersetzen versucht der Helfer, die vorherigen Dateien wiederherzustellen. Ein Stromausfall kann eine manuelle Neuinstallation erfordern.

**Fedora-Updates in szAV öffnen** führt im Browser direkt zur lokalen [Updateverwaltung von szAV](http://127.0.0.1:8440/#updates). Der lokale szAV-Dienst muss laufen. Auswahl, Freigabe und Fortschritt der Systemupdates bleiben dort. Der Link selbst startet kein Systemupdate.
