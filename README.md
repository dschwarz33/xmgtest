# XMG Thermik

Control Center für das XMG NEO 16 A25 unter Fedora und KDE. Die Qt-Oberfläche und die Konsole `ktc` teilen sich denselben C++20-Kern.

[Dashboard und Prozesse](docs/DASHBOARD.md) · [Gamer Modus](docs/DASHBOARD.md#gamer-modus) · [Konsole](docs/KONSOLE.md) · [Versionsverlauf](CHANGELOG.md) · [Entwicklung](CONTRIBUTING.md)

![XMG Thermik mit simulierten Beispieldaten](docs/ControlCenter.png)

## Funktionen

| Bereich | Möglichkeiten |
| --- | --- |
| Dashboard | CPU, GPU, RAM, Netzwerk, Laufwerke, USB-Aktionen und gruppierte Prozesse |
| Gamer Modus | App-Regeln mit „Eine“ oder „Alle“, Rückkehrmodus, Regeltest, Notebook-Kühlung, OASIS und WLAN |
| [Netzwerk](docs/DASHBOARD.md#netzwerk) | Download, Upload, WLAN-Signal und optionaler Router-Test mit Latenzverlauf |
| [Energie](docs/DASHBOARD.md#energie) | CPU- und GPU-Leistung mit Verlauf und Spitzenwerten sowie Vorschau und Verwaltung der Energieprofile |
| Diagnose | Sensorverläufe, Aufnahmen, Vorfälle und Netzwerkdiagnose |
| Benchmark | Messläufe planen und Ergebnisse vergleichen |
| [OASIS](docs/DASHBOARD.md#oasis) | Eigene Kühlung koppeln, Profile speichern, Kurvenstart freigeben, Beleuchtung und Protokoll |
| [Mitteilungen](docs/DASHBOARD.md#mitteilungen) | Optionale Hinweise bei thermischer Drosselung von CPU oder NVIDIA-GPU |
| Update | App-Freigaben prüfen und zur lokalen Fedora-Updateverwaltung wechseln |

Die Abbildungen zeigen simulierte Messwerte. Welche Sensoren und Steuerfunktionen verfügbar sind, hängt von Modell, Firmware und Treibern ab. Dieses unabhängige Projekt ist auf das genannte Gerät ausgerichtet.

## Build und Installation

Benötigt werden Linux, Git, ein C++20-Compiler, CMake ab 3.22, Ninja, pkg-config, Qt ab 6.4 mit Widgets, Core, Concurrent, Network, D-Bus und SVG sowie Python 3. Für die vollständigen Tests werden zusätzlich D-Bus, die Python-Bindungen für D-Bus und GObject sowie Node.js verwendet. XCB Present und NVML sind optional. Für USB-Aktionen sind UDisks2 und ein aktuelles `lsblk` erforderlich.

```sh
git clone --branch release/v0.30.0 --single-branch https://github.com/dschwarz33/xmgtest.git
cd xmgtest
umask 077
cmake --preset release
cmake --build --preset release
ctest --preset release
```

Nach erfolgreichen Tests die bisherige App vollständig beenden. Im selben Verzeichnis als normaler Benutzer installieren und die Version prüfen.

```sh
cmake --install "/tmp/keytempcontrol-$USER/release"
~/.local/bin/ktc --version
~/.local/bin/xmg-thermik
```

Die Standardinstallation schreibt nach `~/.local`. Die optionalen Kernel- und Systemkomponenten werden separat verwaltet. Das Starten der Oberfläche erfordert keine Root-Rechte.

## Testkanal

Auf `main` wird entwickelt. Der Updater berücksichtigt ausschließlich explizit freigegebene Zweige im Format `release/vX.Y.Z`. Ab Version 0.25.0 lässt sich die Prüfung unter **Dashboard → Update** aktivieren. Ab 0.27.0 zeigt die App die Änderungen an und übernimmt nach Prüfung und Bestätigung den Download, den lokalen Build, die Installation und den Neustart. Bei älteren Versionen den vorbereiteten Stand über **Beenden und installieren** einspielen und die App erneut öffnen.

Weitere Hinweise zu [Updates und Wiederherstellung](docs/DASHBOARD.md#update) und zum [Melden von Problemen](SECURITY.md).
