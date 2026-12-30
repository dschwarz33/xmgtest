# Versionsverlauf

## 0.30.0

- **Gamer Modus** zeigt zuerst die drei Modi. Darunter bestimmst du, ob eine der ausgewählten Apps oder alle zusammen den Gamer-Modus auslösen. Nach Spielende gilt genau ein Rückkehrmodus. War bisher Gamer selbst der Standard, wähle unter **Sonst** Ausgeglichen oder Energiesparen und schalte die Automatik erneut ein.
- **OASIS** bündelt Geräteauswahl, Kühlkurven und Beleuchtung. Du kannst eigene Profile speichern und einen Kurvenstart beim Öffnen der App gesondert freigeben. Firmware und Übertragungen findest du im **Protokoll**.
- **Einstellungen → Mitteilungen** bietet optionale Desktop-Hinweise für thermische Begrenzungen. Reine Strom- und Leistungsgrenzen bleiben stumm.

## 0.29.0

- **Gamer Modus → Übersicht** zeigt für jede Regel die Apps, den aktiven Modus und die Rückkehr nach dem Beenden. Wähle zum Beispiel Gamer für dein Spiel und danach Energiesparen. Mit **Regeln testen** siehst du die Wirkung vor dem Einschalten.
- **Kühlung** trennt die gemessene Drehzahl vom Kurvenwert. Bei Programmsteuerung zeigt jeder Lüfter die bestätigte Vorgabe an, wenn eine aktuelle Rückmeldung vorliegt.
- **Netzwerk** zeigt Download, Upload und WLAN-Signal direkt an. **Router live messen** ergänzt den Latenzverlauf und die Ereignisse. Auch mehrere Spitzen rund um dasselbe Scanende werden einzeln gezählt.

## 0.28.0

- **Gamer Modus → Übersicht → Regeln testen** zeigt, welcher Modus bei den gerade laufenden Anwendungen gewinnen würde. Der Test erklärt die Reihenfolge der Treffer und ändert keine Einstellungen.
- **Energie** zeigt die Leistung von CPU-Paket und GPU einzeln und zusammen. Jede Kachel enthält einen Verlauf und den höchsten Messwert der letzten 30 Sekunden.
- **XMG-Energieprofile** zeigt Fedora, AMD, NVIDIA und die zugeordneten Modi direkt in der Vorschau. Du kannst Profile kopieren und eigene, unbenutzte Profile nach Rückfrage löschen.

## 0.27.1

- **Gamer Modus → Einrichten** zeigt auf schmalen Bildschirmen eigene Reiter für Profile und Anwendungen. Auf breiten Bildschirmen stehen beide Bereiche nebeneinander.
- **Update** zeigt auch ohne Internet die letzten Einträge im Versionsverlauf.

## 0.27.0

- **Update** zeigt die Änderungen zur angebotenen Version. Nach einer Bestätigung übernimmt ein eigenes Fenster Download, Kompilierung, Installation und Neustart.
- **Gamer Modus** ordnet die Kacheln von links nach rechts als Gamer, Ausgeglichen und Energiesparen an. Die App-Auswahl lässt sich filtern. Die Übersicht zeigt, welche Anwendung den Modus auslöst.
- **OASIS** lässt sich je Modus mit einer eigenen Lüfter- und Pumpenkurve verknüpfen. Dafür müssen das zugeordnete Gerät verbunden und der Durchfluss bestätigt sein.
- **Kühlung** zeigt das Koordinatensystem und beide Lüfterkurven sofort. Wähle einen Lüfter und ziehe die Punkte auf die gewünschte Höhe.
- **Netzwerk** kann den lokalen Router schon vor dem Spielstart messen. Die Anzeige erklärt, wenn Antworten oder WLAN-Scans fehlen.

## 0.26.0

- **Prozesse** bietet per Rechtsklick das Beenden einzelner Prozesse oder ganzer Gruppen und das Kopieren der PIDs. Vor dem Beenden erscheint eine Rückfrage.
- **Gamer Modus → Übersicht** bündelt Ausgeglichen, Performance und Gamer. Jede Kachel speichert Energie, Kühlung, Netzwerk und Anwendungen. Eine optionale Automatik schaltet zwischen den Modi um.
- **Kühlung** enthält jetzt die Steuerung der internen Lüfter. Eigene Profile lassen sich im Diagramm bearbeiten und unter einem Namen speichern.
- **Energie** zeigt die CPU- und GPU-Leistung, bietet XMG-Energieprofile und verlinkt die AMD- und NVIDIA-Meldungen mit der Systemdiagnose.
- **Netzwerk** behält standardmäßig das aktuelle WLAN bei. Für einen Wechsel des NetworkManager-Profils ist eine ausdrückliche Auswahl erforderlich.

## 0.25.0

- **Prozesse** bündelt gleichnamige Prozesse. Suche, Sortierung und aufklappbare Gruppen erleichtern die Auswahl. Einzelne Prozesse und Gruppen lassen sich nach Bestätigung beenden.
- **Home** bietet Symbole zum Einhängen, Öffnen und Auswerfen von USB-Laufwerken über UDisks2.
- **Update** prüft auf Wunsch beim Start die freigegebenen Versionen. Nach Bestätigung lässt sich der Quellstand lokal bauen und beim Beenden installieren.
- **Fedora-Updates** öffnet die Updateverwaltung des lokalen szAV-Dienstes.

## 0.24.0

- Das Control Center erhält ein Seitenmenü, Reiter und ein Live-Dashboard mit Messwerten, Laufwerken und aktiven Programmen.

## 0.23.0

- WLAN-Profile für Spiele, OASIS-Kurven und die lokale Diagnosekonsole kommen hinzu.
