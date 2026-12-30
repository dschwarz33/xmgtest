# XMG Thermik über die lokale Konsole bedienen

Stand 0.30.0. Die Konsole verwendet die laufende App oder den Sitzungsdienst desselben Linux-Benutzers. Sie öffnet keinen Netzwerkport, startet keinen weiteren Sensorleser und schreibt beim Beobachten keine Messdatei. Die interaktive Eingabe kennt nur die Befehle in diesem Dokument. Sie führt keine Betriebssystembefehle aus.

## Schnellstart

```bash
~/.local/bin/ktc --version
~/.local/bin/ktc console status
~/.local/bin/ktc console read
~/.local/bin/ktc console watch 60
```

`ktc console shell` öffnet die interaktive Konsole. Dort nur den Teil nach `console` eingeben, etwa `read` oder `watch 10 --stream`. `exit` oder Strg+D beendet die Konsole. Die App läuft weiter. Strg+C bricht eine laufende Beobachtung ab. Für Skripte und Codex eignet sich der direkte Aufruf mit Versionsprüfung.

```bash
~/.local/bin/ktc --require-version 1 0.30.0 console watch 60 --stream
```

Eine Antwort besteht aus einer JSON-Zeile. Bei `--stream` kommt zuerst je eine Zeile pro neuem Messpunkt, danach die Zusammenfassung. Prüfe Exitcode, `api`, `version`, `command` und `ok`. Bei Einzelaufrufen bedeutet 0 Erfolg, 1 Fehler und 2 ungültige Eingabe. Die interaktive Konsole liefert 1, wenn eine Zeile fehlschlug. Leere Zeilen werden übersprungen. Eine Eingabe darf höchstens 512 Byte umfassen. Argumente mit Leerzeichen, Variablen, Verkettungen und Umleitungen werden in der Konsole nicht interpretiert.

## Befehle

Alle Angaben in Großbuchstaben sind Platzhalter. Jeder Steuerbefehl erfordert ein abschließendes `--apply` und dieselbe Programmversion auf beiden Seiten. `--apply` bestätigt die Ausführung technisch. Die Entscheidung über Änderungen liegt beim Benutzer.

| Nach `ktc console` | Wirkung |
| --- | --- |
| `help` oder keine Argumente | Syntax und Seitennamen auch ohne Sitzung anzeigen. |
| `status` | Sitzung, Version, aktuelle Ansicht, laufende Aufträge, Aufnahmestatus und den vorhandenen OASIS-Status abrufen. |
| `read` | Zusätzlich den neuesten kompakten Messpunkt unter `sample` ausgeben. |
| `watch SEKUNDEN` | 1 bis 3600 Sekunden im RAM auswerten. Nur das Ergebnis ausgeben. |
| `watch SEKUNDEN --stream` | Zusätzlich die einzelnen Messpunkte auf stdout ausgeben. |
| `history SEKUNDEN [--summary]` | Letzte 1 bis 300 Sekunden lesen. Optional nur Statistik und Abdeckung abrufen. |
| `events [SEKUNDEN]` | Messpunkte mit Ereignissen und Signalen aus bis zu 300 Sekunden anzeigen. Vorgabe 300 Sekunden. |
| `health` | Systemwerte, Eigenüberwachung und App-Zustand zusammen abrufen. |
| `self` | Prozessverbrauch, Puffer, Leserzeiten, Fehler und Messqualität prüfen. |
| `selftest` | Vorhandene Messfelder passiv auf Verfügbarkeit und Gültigkeit prüfen. Kein Lasttest. |
| `limits` | Aktuelles Profil, Takte, Leistungsgrenzen und AMD- sowie NVIDIA-Signale anzeigen. |
| `cooling` | Temperaturen, Drehzahlen, Stellwerte und OASIS-App-Status lesen. |
| `trace` | Zustand und Kennung des Takt-Traces in der laufenden GUI lesen. |
| `trace start TOKEN MHZ VORLAUF_S NACHLAUF_S --apply` | Einmalig einen Takt-Trace im RAM aktivieren. Vorlauf 0 bis 300, Nachlauf 0 bis 120 Sekunden. |
| `trace stop TOKEN --apply` | Den aktiven Trace mit passender Kennung beenden. |
| `shell` | Interaktive Konsole öffnen. Dort beendet `exit` die Eingabe. |
| `show SEITE --apply` | Fenster öffnen oder wiederherstellen und die Seite auswählen. Führt keinen Test und keine Profiländerung aus. |
| `record start TOKEN --apply` | Manuelle Aufnahme im RAM starten. Ungesicherte Aufnahmen blockieren den Start. |
| `record stop TOKEN --apply` | Genau die bezeichnete manuelle Aufnahme stoppen. Export als CSV oder JSONL über **Diagnose → Messung**. |
| `mark SITZUNGS_ID VORLAUF_S NACHLAUF_S --apply` | Vorfall mit 0 bis 300 Sekunden Vorlauf und 0 bis 120 Sekunden Nachlauf markieren. Speicherort abhängig vom Empfänger. |
| `retry VORFALL_ID --apply` | Beim Dienst den fehlgeschlagenen Export des bezeichneten Vorfalls erneut beauftragen. Erfolg des Speicherns separat prüfen. |

### Rückblick nach einem Ruckler

```bash
~/.local/bin/ktc --require-version 1 0.30.0 console history 300 --summary
~/.local/bin/ktc --require-version 1 0.30.0 console events 60
~/.local/bin/ktc --require-version 1 0.30.0 console history 30
```

`history` blickt ab der jüngsten frischen Messung bis zu fünf Minuten zurück. Der Ring läuft mit der Oberfläche, bei minimiertem Fenster und im Sitzungsdienst. Weder eine vorher gestartete manuelle Aufnahme noch eine Datei ist nötig. Eine beendete Sitzung lässt sich damit nicht wiederherstellen. Nach dem Aufwachen beginnt ein neuer Messabschnitt, sobald der Sammler die Unterbrechung erkennt.

* `history 300 --summary` liefert Statistik und Abdeckung. `history 300` enthält zusätzlich alle kompakten Zeilen in `samples`, aufsteigend nach Messzeit. Die Ausgabe kann mehrere MiB umfassen. `events` liefert unter `events` nur die Messpunkte mit klassifizierten Meldungen, aktiven Signalen oder Verlusthinweisen. Seine Statistik bezieht sich auf das ganze abgefragte Fenster.
* `end_time` und `end_us` bezeichnen den fixierten letzten Messpunkt, `anchor_age_ms` sein Alter bei Abfragebeginn. `offset_ms` ist relativ dazu, zum Beispiel −2000 für zwei Sekunden zuvor. Für die Gleichzeitigkeit `seq` und `mono_us` prüfen. Die Feldgültigkeit gilt zur damaligen Aufnahme. Eine historische Zeile ist kein aktueller Steuerwert.
* `requested_s` ist der gewünschte Zeitraum. `span_ms` misst die Zeit zwischen dem ersten und letzten gelieferten Punkt. `covered_start=false` bedeutet fehlende Abdeckung am Anfang. `gaps` zählt fehlende Sequenznummern und `long_intervals` Abstände über zwei Sekunden. Eine junge Sitzung liefert einen nutzbaren Teilverlauf mit `complete=false`.
* `activity.flags` beschreibt Zustände dieser Probe. `activity.events` enthält höchstens 16 bereinigte Meldungen mit eigenem `mono_us`. Das Fenster filtert die Trägerprobe. Eine darin nachgereichte Meldung kann älter sein. `activity_samples` zählt betroffene Zeilen, keine separaten Vorfälle. Ein anhaltendes GPU-Limit kann in vielen Zeilen erscheinen. Ein erkannter XPresent-Ruckler erscheint einmal als `kind=stutter` am Beginn des Einbruchs. Markierungen aus dem separat gehaltenen Vorfall bleiben im Vorfallexport.
* `omitted_events` zählt bekannte Auslassungen einschließlich gefilterter Meldungen und Überläufe mit bekannter Anzahl. `overflow_samples` zählt jede Probe mit `activity.overflow=true` einmal. Überläufe der Netzwerkereignisse und aus der Kurzliste verdrängte Überlaufhinweise zählen mit. Ein Überlauf von Netzwerkereignissen sagt nichts über den Paketverlust aus. Die Werte können sich überschneiden. `complete` berücksichtigt Abdeckung, Lücken und Ereignisverluste. Auch bei `complete=true` kann ein Sensor fehlen. Immer die gültige Stichprobenzahl des Messfelds prüfen.
* `journal_gaps` summiert die Zuwächse des Journal-Lückenzählers ab dem ersten Messpunkt im Fenster. `activity.journal_gaps` zeigt den jeweiligen Zuwachs. Bei einer Lücke gilt `complete=false`. Die Zahl fehlender Meldungen ist unbekannt und erhöht `omitted_events` daher nicht.
* Pro Antwortseite werden höchstens 16 Zeilen übertragen. Zielprozess, Sitzung, Version, Endzeit und Fortsetzungszeitpunkt werden geprüft. Die zehn Sekunden für die Abfrage beginnen vor der Ermittlung des Empfängers und schließen die Sitzungsprüfung sowie alle Seiten ein. Pro Busaufruf bleiben höchstens 2,5 Sekunden und höchstens die noch verfügbare Gesamtzeit. Fehlt vor der ersten Seite bereits der älteste benötigte Messpunkt, bricht die Abfrage ab. Das gilt auch bei einem späteren Verlust einer ungelesenen Zeile oder einem Wechsel des Messabschnitts. Es gibt keine automatische Wiederholung in einer anderen Sitzung.

### Takt-Trace über die Konsole

`ktc console trace` liefert `trace.token`, `active`, `available`, `below_mhz`, `before_s` und `after_s`. Für die Bedienung ist eine passende, freie Oberfläche mit frischen Proben nötig. Ohne aktuelle Probe ist `available=false`. Ein aktiver Trace lässt sich im Fenster auch bei ausgefallener Messung stoppen. Eine zwischenzeitliche Änderung über die Konsole verwirft eine noch nicht abgeschlossene Betätigung des Schalters.

1. Nach ausdrücklichem Auftrag die freie Kennung aus `trace.token` einsetzen, etwa in `ktc console trace start TOKEN 1000 120 30 --apply`. Der Aufruf setzt die sichtbare Grenze und die beiden Zeitfenster. Er ändert keine CPU-Einstellung.
2. `app.trace.active` und die zurückgelesenen Parameter prüfen. Die neue Kennung aus `app.trace.token` gehört zum gestarteten Trace. Die Grenze ist strikt kleiner als der eingegebene Wert zwischen 1 und 8000 MHz. Bei 600 MHz löst ein gemessener Takt von 603 MHz folglich nicht aus. Zwei aufeinanderfolgende gültige Messpunkte unter der Grenze markieren einen Vorfall im RAM. Es gelten dieselben Regeln wie im Fenster.
3. Nur den selbst gestarteten, weiterhin aktiven Trace mit `ktc console trace stop TOKEN --apply` und seiner Startbestätigung stoppen. Eine neue Aktivierung, Änderung der Parameter oder automatische Auslösung ändert den Token. Nach Auslösung `pending` und `unsaved` prüfen. Den Vorfall unter **Diagnose → Vorfälle** sichern. Das Beenden der Konsole stoppt einen aktiven Trace nicht.

### Eigenüberwachung

Unter **Diagnose → System** zeigt XMG Thermik den eigenen CPU- und RAM-Verbrauch, die Anzahl der gespeicherten Messpunkte, Sequenzlücken und die letzten erfolgreichen Bearbeitungszeiten der drei Sensorleser an. Bei ausbleibenden Messungen verschwindet die Anzeige. Solange das Fenster minimiert ist, läuft die Erfassung weiter. Die Tabelle und die Eigenüberwachung werden erst beim Einblenden wieder aktualisiert.

`ktc console self` zeigt den Zustand des erfassenden GUI- oder Dienstprozesses. `ktc console health` ergänzt aktuelle Systemwerte und den App-Zustand. Bei einem stockenden Messstrom können `ready=false` und `system=null` zusammen mit der letzten Diagnose zurückkommen, solange der Sitzungsbus antwortet. `self.seq` und `self.age_ms` beziehen sich auf die Eigenüberwachung. Die kurz danach gelesene Probe `system.seq` kann bereits neuer sein. Beide Antworten müssen vom selben Empfänger und aus derselben Sitzung stammen.

Für die Gültigkeit berücksichtigt die Konsole vorsichtshalber die gesamte Abfragezeit ab Anforderung des jeweiligen Zustands. Dabei kann das ausgewiesene Alter etwas höher ausfallen. Nach fünf Sekunden sind die Leserwerte der Probe nicht mehr aktuell und `self.readers` ist leer. Ein abgelaufenes Prozessfeld erscheint als `null`. Erkennt die Konsole während der Abfrage eine Unterbrechung der Zeitbasis, bricht sie ab.

| Bereich unter `self` | Bedeutung |
| --- | --- |
| `process` | `cpu_pct` misst die CPU-Zeit aller Threads des Hauptprozesses. 100 % entsprechen einem ausgelasteten logischen Kern. Separate Sensorprozesse fehlen in diesem Wert. `threads`, `rss_mib` und `peak_rss_mib` zeigen Threadzahl, residenten Speicher und Höchststand. |
| `process.write_bytes` | Linux-Schreibzähler des Prozesses aus `/proc/self/io`. `write_delta_bytes` gilt für `interval_ms`. Beendete, eingesammelte Kinder können enthalten sein. Der Wert misst keinen physischen SSD-Verschleiß. |
| `process.rss_growth_hint` | Hinweis bei mindestens 16 MiB Zunahme über mindestens 60 Sekunden mit wenigstens drei Anstiegen ohne Rückgang. Die normale Füllung der Messpuffer kann das auslösen. `null` steht für eine fehlende Vergleichsbasis. Ein Speicherleck lässt sich daraus allein nicht ableiten. |
| `sampling` | Ein Hintergrundthread liest im Normalbetrieb alle fünf Sekunden. Es läuft höchstens eine Abfrage gleichzeitig. Bei Standby während des Lesens verwirft er die Messung. Die nächste Probe nach Abschluss der Abfrage darf sofort eine neue Basis liefern. `pending_ms`, `overdue` und `start_failed` zeigen Verzögerung oder Startfehler. Die erste CPU-Last und das Schreibdelta benötigen zwei gültige Abfragen. Prozesswerte verfallen nach zehn Sekunden oder bei erkannter Zeitunterbrechung. |
| `buffers` | `history_rows`, `history_capacity`, `history_span_ms` und `held_rows` betreffen den Ring und den separat gehaltenen Vorfall. `history_json_bytes_estimate` schätzt die JSON-Nutzdaten anhand einer repräsentativen Zeile. Der tatsächliche Speicherverbrauch kann abweichen. `app.recording.bytes` zeigt die gepackten Daten der manuelle Aufnahme. |
| `delivery` | `last_cycle_us` und `max_cycle_us` messen den Erfassungsabschnitt von `begin_us` bis `mono_us`. Hinzu kommen Sequenzlücken, ausgelassene GUI-Zustellungen und getrennte Zähler für verlorene GUI- und Journalereignisse. |
| `quality` | Anzahl gültiger, veralteter, fehlerhafter, nicht verfügbarer und nicht unterstützter Messfelder der jüngsten Probe. |
| `readers` | `board`, `gpu` und `peripheral` beschreiben die lokalen Lesekanäle. `last_worker_us` und `max_worker_us` messen erfolgreiche Bearbeitung im Leser. `last_us` und `max_us` schließen Start und Zeit bis zur Abholung ein. `last_early_us` betrifft eine vorgezogene Drehzahlantwort. Das sind keine isolierten Kernel-Laufzeiten. |

`requests` zählt zugelassene Versuche. Fehlt vor dem Start eine gültige Zeitbasis, sendet der Leser keine Anfrage. Ein Uhrfehler bei einer laufenden Anfrage zählt als `io_error`. `completed`, `cancelled`, `timeouts`, `protocol_errors`, `io_errors` und `start_errors` zählen die jeweiligen Abschlüsse. `early_completed` zählt gültige Teilantworten zusätzlich. `pending`, `pending_us` und `overdue` beziehen sich auf den Zeitpunkt der Probe. Ein erfolgreich empfangenes Paket kann fehlende Sensorwerte enthalten. Der passive `selftest` meldet deshalb separat `valid`, `partial` oder `error` unter `result`. `ok=true` bestätigt die Ausführung der Prüfung.

### Ansicht öffnen

Beispiel für die Kühlleistung auf dem Bildschirm des Benutzers, `ktc console show performance --apply`. Ein Fokuswechsel kann das laufende Spiel beeinflussen. Bei einer reinen Beobachtung das Fenster im Hintergrund lassen.

| Seite | Ziel |
| --- | --- |
| `dashboard` | Dashboard → Home |
| `processes` | Dashboard → Prozesse |
| `update` | Dashboard → Update |
| `gamermode` | Gamer Modus → Übersicht |
| `cooling` | Gamer Modus → Kühlung |
| `energy` | Gamer Modus → Energie |
| `gaming` | Gamer Modus → Netzwerk (WLAN-Modus) |
| `diagnostics` | Diagnose → Live-Diagramme |
| `measurements` | Diagnose → Messung |
| `incidents` | Diagnose → Vorfälle |
| `curves` | Gamer Modus → Kühlung mit geöffnetem Kurveneditor |
| `performance` | Diagnose → Kühlleistung |
| `network` | Diagnose → Netzwerk |
| `system` | Diagnose → System |
| `benchmark` | Benchmark |
| `oasis` | OASIS → Übersicht |
| `oasis-log` | OASIS → Protokoll |
| `settings` | Einstellungen → Allgemein |
| `notifications` | Einstellungen → Mitteilungen |

### Eine Aufnahme steuern

1. `ktc console status` lesen. Voraussetzung sind `mode=gui`, `same_version=true` und `app.busy=false`. Unter `app.recording` stehen `active`, `unsaved`, `samples` und `token`.
2. Wenn frei, den gelesenen Token in `ktc console record start TOKEN --apply` einsetzen. Die erfolgreiche Antwort enthält `app.recording.active=true` und einen neuen Token. Diesen für genau diese Aufnahme aufbewahren.
3. Mit `ktc console record stop TOKEN --apply` und dem Token der laufenden Aufnahme stoppen. Bei einem Konflikt den neuen Zustand lesen. Niemals eine andere, inzwischen gestartete Aufnahme stoppen. Auch nach Ablauf des Aufnahmelimits und nach dem Export wechselt die Kennung.
4. `active=false` und `unsaved` prüfen. Gespeichert wird erst über **Diagnose → Messung → Export**. `watch` läuft davon unabhängig.

### Einen Vorfall markieren

`session_id` aus demselben `status` übernehmen. Beispiel für zwei Minuten davor und 30 Sekunden danach, `ktc console mark SITZUNGS_ID 120 30 --apply`. Der tatsächlich vorhandene Vorlauf kann kürzer sein. Eine automatische Überwachung, laufender Nachlauf oder belegter Vorfall kann die Markierung sperren.

* Bei `mode=gui` liegt der Vorfall im RAM unter **Diagnose → Vorfälle**. `pending` steht für den Nachlauf, `unsaved` auf oberster Ebene für den Diagnosevorfall.
* Bei `mode=service` schreibt der Dienst Vorfälle privat unter `$XDG_STATE_HOME/ktc/incidents`, standardmäßig `~/.local/state/ktc/incidents`. Ein laufender `mode=watch` kann ein eigenes Ausgabeziel besitzen oder nach der Markierung enden. Vorher klären, ob das gewünscht ist.
* Nur bei `can_retry=true` die aktuelle `incident_id` für `retry` verwenden. Danach `writing`, `saved_count` und `post_complete` sowie bei Bedarf `ktc session status` mit `capabilities.last_error` und `last_folder` prüfen. Ein bestätigter Auftrag allein belegt keinen erfolgreichen Export.

## Messwerte richtig lesen

* `session_id`, `seq`, `segment`, `time`, `mono_us` und `age_ms` ordnen einen Messpunkt zu. `null` bedeutet fehlend, abgelaufen oder unbrauchbar. Eine gemessene Null bleibt 0. Auf `read` bezogen stammt der App-Zustand aus der Statusabfrage kurz vor der Messwertabfrage. Das sind keine zeitgleichen Hardwareabfragen.
* `cpu_c`, `ccd1_c`, `ccd2_c`, `amd_soc_c` und `gpu_c` stehen für Temperaturen in °C. `cpu_w` ist die Paketleistung, `gpu_w` die GPU-Leistung. `cpu_gpu_w` addiert beide gültigen Werte derselben Zeile. Der Verbrauch des ganzen Laptops an der Steckdose ist damit unbekannt.
* `cpu_mhz` ist der Median der ausreichend aktiven logischen CPUs der bevorzugten Cache-Gruppe. `core_min_mhz` berücksichtigt alle gültigen aktiven Kerne. `cpu_near_600mhz` und `core_near_600mhz` kennzeichnen 550 bis 650 MHz einschließlich. `cpu_le_1000mhz` und `core_le_1000mhz` verwenden höchstens 1000 MHz. Ein langsamer Einzelkern, der Median und ein FPS-Einbruch sind verschiedene Beobachtungen.
* `cpu_pct`, `gpu_pct`, `cpu_epp`, `profile`, `cpu_limit_mhz`, `cpu0_limit_mhz`, `gpu_enforced_limit_w`, `amd_flags`, `gpu_thermal`, `gpu_power_cap` und `gpu_power_brake` helfen bei der Einordnung. `cpu0_limit_mhz` bezieht sich nur auf CPU 0. `fps` und `worst_ms` benötigen gültige Bildzeitdaten. Weitere Felder betreffen Akku, RAM und Grafikspeicher.
* `fans` enthält interne Drehzahlen in U/min. `fan_mode` zeigt die Zuständigkeit. `fan_readback1_pct` und `fan_readback2_pct` sind zurückgelesene Stellwerte. `fan_errno` ist der Fehlercode des Treibers. Für die vollständige Rückmeldung `ktc fans control` verwenden.
* `watch` beginnt mit dem neuesten verfügbaren Wert, liest alle 400 ms und zählt jede Sequenz einmal. `duplicates` sind wiederholte Abfragen desselben Werts. `gaps` zählt übersprungene Sequenznummern und `long_intervals` Abstände über zwei Sekunden zwischen verschiedenen Messpunkten. Beide Arten von Lücken sowie ein Abbruch führen zu `complete=false`. Ein Sitzungswechsel, ein Segmentwechsel oder ausbleibende Messpunkte können zum Abbruch mit Teilergebnis führen.
* Wenn ein Schreibvorgang oder das Leeren des Ausgabepuffers fehlschlägt, beendet sich `ktc` mit einem Fehlercode. Ein Steuerbefehl kann zu diesem Zeitpunkt bereits gewirkt haben. Vor einem erneuten Versuch den tatsächlichen Zustand prüfen.
* `summary.samples` zählt Messpunkte. Zahlen liefern `count`, `min`, `mean` und `max` für gültige Werte. Signale liefern `count` und `true_count`. `amd_flags.detections` zählt die Erkennungen pro Flag. Die Statistik ist weder zeitgewichtet noch eine Zählung getrennter Vorfälle. Für Gleichzeitigkeit Einzelzeilen aus `--stream` ansehen. Kurze Ereignisse zwischen Messpunkten können fehlen.

## WLAN und Bluetooth im App-Status

`ktc console status` liest den vorhandenen Zustand der Oberfläche. Die Abfrage löst weder WLAN-Suche noch Bluetooth-Verbindung aus.

* `app.gaming` enthält `mode` (off, automatic, manual), `phase` und `fresh`. Entscheidend sind `profile_confirmed` für das aktive Ziel und `profile_owned` für einen eigenen Wechsel. `guard_requested` und `guard_ready` bezeichnen Anforderung und lokale Bereitschaft der Scanregel. Sie belegen keine vollständige Funksperre. `probing`, `router_ms`, `scans`, `spikes` und `nearby` beschreiben die laufende Beobachtung. `uncertain` fordert die Prüfung des aktiven Profils. Es werden keine WLAN-Namen oder Adressen ausgegeben.
* Die zusätzliche Messung **Router live messen** bleibt auf die sichtbare Netzwerkseite beschränkt. `app.gaming` beschreibt weiterhin den Spielmodus. Während er auf ein Spiel wartet, können seine Messwerte daher leer bleiben.
* `app.oasis.auto_connect` meldet die Freigabe für diese Gerätezuordnung. `connecting` zeigt einen laufenden Versuch, `connected` die zuletzt bestätigte Verbindung und `auto_paused` einen blockierten automatischen Wiederanlauf. `curve_ready` erfordert normalen Durchfluss, aktuelle Sensoren und einen freien Helfer. Fehlende Messwerte bleiben `null`.

## OASIS und vorhandene Gerätebefehle

`app.oasis` liest ausschließlich den App-Zustand, ohne Bluetooth-Zugriff. `phase` zeigt den Zustand der Kurvenautomatik. `curve_autostart` zeigt die passende Startfreigabe für Gerät und Kurven an. `curve_pending` meldet, ob die Startprüfung noch aussteht. Diese Felder bestätigen keine Übertragung. `off` lässt die tatsächlichen Pumpen- und Lüfterwerte offen. `busy` kennzeichnet eine laufende Anfrage. `fresh` und `age_ms` beziehen sich auf die letzte Geräteabfrage. Firmware und Durchfluss verfallen nach spätestens 60 Sekunden oder bei einer ungültigen Zeitbasis. Bei diesem Gerät bedeutet `flow_code=2` normalen Durchfluss. `last_write` beschreibt die letzte Übertragung mit eigenem Alter, Zahl der bestätigten Pakete und gegebenenfalls `ack_pump_pct` und `ack_fan_pct`. `setpoints_verified=false` bleibt bestehen. Ein bestätigter Schreibvorgang liefert keine gemessene Drehzahl.

Die folgenden Befehle gehören direkt zu `ktc` und werden **außerhalb** von `console shell` aufgerufen. Sie behalten ihre eigenen Freigaben, Sperren und Geräteprüfungen. Platzhalter durch geprüfte Werte ersetzen.

| Direkt im Terminal | Verwendung |
| --- | --- |
| `ktc status`, `ktc help` | Lokale Bestandsaufnahme unabhängig vom Sitzungsbus und vollständige Befehlsübersicht. |
| `ktc session status`, `ktc session snapshot` | Ausführliche Diagnose einschließlich Qualitätsdaten. Diese Ausgabe kann private Systemdaten enthalten. |
| `ktc measure --seconds 60 --interval-ms 250 --poe2` | Eigenständige Messung, wenn ausdrücklich benötigt. Startet eigene Leser. |
| `ktc profile status` | Aktives Fedora-Profil direkt lesen. |
| `ktc profile set ZIEL --from IST --apply` | Nur nach Auftrag mit aktuellem Ausgangswert. Mögliche Profile sind `balanced`, `performance` und `power-saver`. Danach zurücklesen und die Wirkung getrennt messen. |
| `ktc fans status`, `ktc fans control` | Treiber und aktuelle Zuständigkeit prüfen. |
| `ktc fans test --apply`, `ktc fans run --seconds DAUER --apply` | Aktive Übernahme nur für einen ausdrücklich beauftragten Versuch. Anschließend `mainboard_confirmed` und `control.mode` prüfen. |
| `ktc oasis saved` | Lokale Zuordnung ohne Funk lesen. |
| `ktc oasis connect saved:ID --apply` | Bestätigtes Gerät verbinden und Verbindung halten. Nur bei ausdrücklichem Suchauftrag zusätzlich `--discover` vor `--apply` verwenden. |
| `ktc oasis status saved:ID` | Aktive Bluetooth-Abfrage der bestätigten eigenen OASIS. |
| `ktc oasis set saved:ID LÜFTER PUMPE --dry-run` | Prozentwerte ohne Senden prüfen. Reihenfolge beachten. |
| `ktc oasis led saved:ID MODUS R G B --dry-run` | LED-Vorschau ohne Senden. Modi sind `static`, `breathe`, `colorful`, `breathe-color` und `off`. |
| `ktc autostart status` | KDE-Autostart prüfen. |

Bei OASIS die `id` von `ktc oasis saved` verwenden. Nur bei bestätigter Betriebsbereitschaft und ausdrücklichem Auftrag mit den gewählten Werten `--dry-run` durch `--apply` ersetzen. Keine parallelen manuellen Befehle bei laufenden Kurven. Bei Teilübertragung, Gerätewechsel oder fehlender Bestätigung zuerst den Zustand klären. Der interne Kurvenauftrag gehört der App.

## Grenzen und Fehler

Die Anwendung nutzt den lokalen D-Bus der Benutzersitzung. Prozesse im selben Benutzerkonto sind Teil dieser Vertrauensgrenze. Sitzungskennung, Auftragskennung und Aufnahmetoken schützen vor Verwechslung und verspäteten Aufträgen. Sie sind keine Passwörter. Die Konsole akzeptiert weder Pfade noch freie Gerätebefehle. Bei `same_version=false` ist nur kompatibles Lesen möglich. Bei `app=null` ist keine steuerbare Oberfläche an diesem Empfänger verfügbar. Bei `reason=unconfirmed` zuerst den Zustand prüfen, den Befehl nicht automatisch wiederholen.

Für tiefere Diagnosen im Projekt die Dateien `docs/DIAGNOSE.md`, `docs/LUEFTER.md`, `docs/OASIS.md` und `docs/ENERGIE.md` heranziehen.
