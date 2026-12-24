<p align="center">
  <img src="docs/images/icon.png" width="112" height="112" alt="Symbol von Enshrouded Minimap Plus">
</p>

<h1 align="center">Enshrouded Minimap Plus</h1>

<p align="center">
Eine runde Minimap direkt im Spielbild: eine Pergamentkarte mit dem Nebel des Spiels und den Symbolen deiner Weltkarte.<br> In
Höhlen zeigt sie den Grundriss der Höhle und die Wege, die du gelaufen bist.
</p>

<p align="center">
  <a href="https://github.com/yourShika/Enshrouded-Minimap-Plus/releases"><b>Download</b></a> ·
  <a href="docs/README.md"><b>Dokumentation</b></a> ·
  <a href="README.md"><b>English</b></a>
</p>

<p align="center">
  <a href="https://github.com/yourShika/Enshrouded-Minimap-Plus/releases"><img alt="Neueste Version" src="https://img.shields.io/github/v/release/yourShika/Enshrouded-Minimap-Plus?label=Version&color=D09C4E"></a>
  <img alt="Windows 10 und 11, 64 Bit" src="https://img.shields.io/badge/Windows-10%20%7C%2011%20x64-3F8579">
  <img alt="Enshrouded Build 27410447" src="https://img.shields.io/badge/Enshrouded-Build%2027410447-3F8579">
  <img alt="Loader: Shroudtopia 0.1.1 oder Enshrouded Modloader" src="https://img.shields.io/badge/Loader-Shroudtopia%200.1.1%20%7C%20Enshrouded%20Modloader-3F8579">
  <a href="LICENSE"><img alt="MIT-Lizenz" src="https://img.shields.io/badge/Lizenz-MIT-15211F"></a>
</p>

> [!NOTE]
> **Diese Seite beschreibt Version 2.0.0, die noch nicht veröffentlicht ist.** Die Tests ohne Spiel sind bestanden, und das
> Spiel startete damit bis ins Hauptmenü; das Spielen in einer Welt ist noch nicht geprüft. Der neueste Download ist
> [1.0.0](https://github.com/yourShika/Enshrouded-Minimap-Plus/releases/tag/v1.0.0), nur für Shroudtopia 0.1.1, mit
> [eigener Anleitung](https://github.com/yourShika/Enshrouded-Minimap-Plus/tree/v1.0.0). Für den Enshrouded Modloader (0.9.0)
> gibt es noch keinen Download.

---

<p align="center">
  <img src="docs/images/ingame.png" width="98%" alt="Das Spiel mit der Minimap unten rechts und dem Baubereich eines Flammenaltars als gestrichelter Linie">
</p>
<p align="center">
  <img src="docs/images/map-surface.png" width="32%" alt="Oberfläche: erkundetes Land als Pergament, Rauch, blauer Schleier, Symbole und Baubereiche der Altäre">
  <img src="docs/images/map-markers.png" width="32%" alt="Symbole um den Spieler: markierter Punkt, eigener Pin, Grabstein, Ort, Ping und ein Mitspieler">
  <img src="docs/images/map-cave-levels.png" width="32%" alt="Höhle: deine Etage hell, die Etagen darüber und darunter dunkler, dazu dein Weg">
</p>
<p align="center"><sub>Oben: ein echtes Bildschirmfoto von Version 1.0.0. Runde Bilder: vom Renderer der Mod außerhalb des Spiels
gezeichnet, an Testorten.<br>Das mittlere zeigt die kleinen Symbole um den Spieler; Mitspieler und Pings erscheinen mit den
aktuellen Spielversionen nicht.</sub></p>

## Was sie kann

**An der Oberfläche**

- **Pergamentkarte mit echtem Nebel.** Erkundetes Land ist Pergament, der Rest dunkler Rauch, live aus dem Nebel des Spiels gelesen.
  Dazu Höhenlinien, ein N für Norden, dein Blickfeld und dein Pfeil.
- **Schleier.** Blaue Wolken zeigen, wo er liegt. Stellst du mit `flame_level` die Stufe deiner Flamme ein, wird Schleier darüber
  lila.
- **Die Symbole deiner Weltkarte**, und nur diese: Orte, Altäre, Personen, deine Pins und Grabsteine. Hinweise sind blass.
- **Dein markierter Punkt** leuchtet sanft auf und bleibt am Rand, wenn er weit weg ist. Entfernte Pins werden dort zu kleinen
  Strichen.
- **Flammenaltäre.** Eine gestrichelte Linie zeigt den Baubereich jedes deiner Altäre, je nach Stufe 40 bis 160 m.

**In Höhlen**

- **Sie schaltet von selbst um:** in einer Höhle nach etwa 2 Sekunden, in den Hallen der Erloschenen sofort, und auf offenem Gelände
  nach höchstens 2 Sekunden zurück.
- **Der Grundriss** von Höhlen, Minen, Nachttempeln und den Hallen der Erloschenen, die Wände als Tintenlinie. Darüber liegen die
  Wege, die du gelaufen bist.
- **Alle Etagen gleichzeitig.** Deine ist hell, die anderen sind dunkler, je weiter sie über oder unter dir liegen. Goldene Pfeile
  zeigen Treppen, Leitern und Schächte, ein Ring zeigt, wo du hereingekommen bist.
- **Sie merkt sich deine Wege** für jede Welt. So wächst die Karte mit jedem Besuch.

**Das Bild**

- **Direkt ins Spielbild gezeichnet,** ohne eigenes Fenster und ohne Overlay-Programm.
- **SDR und HDR10** mit passenden Farben und passender Helligkeit.
- **Größe, Platz und Aussehen** kannst du einstellen, und das alte Aussehen („classic“) gibt es weiterhin.

## Installieren

Du brauchst Windows 10 oder 11 (64 Bit; Linux, Wine und Proton sind nicht geprüft), die Steam-Version von Enshrouded, die aktuelle
**Microsoft Visual C++ 2015-2022 Redistributable (x64)** (auf den meisten Spiele-PCs schon da; sonst
bei Microsoft nach „Latest supported Visual C++ Redistributable“ suchen) und **einen** der beiden Loader.

### Mit Shroudtopia

1. Installiere [Shroudtopia](https://github.com/s0t7x/shroudtopia/releases) 0.1.1 und starte das Spiel einmal damit.
2. Beende Enshrouded und lade unter [Releases](https://github.com/yourShika/Enshrouded-Minimap-Plus/releases) die Zip, die mit
   `-shroudtopia.zip` endet.
3. Entpacke sie **in den Spielordner** (Steam: Rechtsklick auf Enshrouded › Verwalten › Lokale Dateien durchsuchen) und ersetze
   vorhandene Dateien. Deine Höhlenwege in `mods\minimap_mod\cave_trails` können bleiben.
4. Starte das Spiel. Die Minimap erscheint unten rechts, sobald du in einer Welt bist.

### Mit dem Enshrouded Modloader

1. Beende Enshrouded und öffne den Launcher des [Enshrouded Modloaders](https://github.com/yourShika/Enshrouded-Modloader).
2. Wähle „Paket installieren“ und dann die Zip, die mit `-esl.zip` endet. Nicht entpacken.
3. Starte das Spiel im Launcher mit einem Profil, in dem die Minimap an ist.

Einstellungen und Höhlenwege aus Shroudtopia werden übernommen, die alten Dateien bleiben liegen. Es läuft immer nur eine Minimap.
Lädt Shroudtopia die alte noch, öffne im Launcher „Andere Loader“ und wähle „Shroudtopia ausschalten“. Das schaltet alle Mods von
Shroudtopia aus; dort nimmst du es auch wieder zurück.

**Entfernen:** Lösche `mods\minimap_mod`, oder wähle im Launcher „Entfernen“. Bei Shroudtopia kopiere vorher `cave_trails`, wenn du
deine Höhlenwege behalten willst.

## Tasten

| Taste | Wirkung |
| --- | --- |
| `F10` oder `*` auf dem Ziffernblock | Minimap ein und aus |
| `+` / `-` | Zoom, auch auf dem Ziffernblock. Die Höhlenansicht hat einen eigenen Zoom |
| `F7` | Höhlenansicht: Automatik, immer Oberfläche, immer Höhle |

Sie wirken nur, solange das Spiel im Vordergrund ist. `F10` und `F7` kannst du ändern. Ist mit `F7` eine Ansicht erzwungen, sitzt am
Rand gegenüber dem N ein kleines Abzeichen: hell mit Pfeil nach oben heißt Oberfläche, dunkel mit Pfeil nach unten heißt Höhle. Nach
Schnellreise, Portal, Wiederbelebung oder beim Verlassen der Welt gilt wieder die Automatik.

## Einstellungen

Mit Shroudtopia stehen sie im Spielordner in `shroudtopia.json` unter `mods` › `minimap_mod`, mit dem Enshrouded Modloader auf der
Seite „Einstellungen“ im Launcher. Fast alles wirkt sofort. Die wichtigsten:

| Einstellung | Werte | Vorgabe |
| --- | --- | --- |
| `position` | `top-right` (oben), `middle-right` (Mitte), `bottom-right` (unten) | `bottom-right` |
| `minimap_size` | 70 bis 160 Prozent | `100` |
| `flame_level` | 0 bis 10; Schleier darüber ist lila, 0 = alles blau | `0` |
| `cave_layout` | `full` (ganzer Grundriss), `near` (etwa 24 m um deine Wege), `off` | `full` |
| `cave_levels` | `all` (alle Etagen), `current` (nur deine) | `all` |

**[Alle Einstellungen](docs/configuration.md)** (auf Englisch), mit Beispiel, Tastennamen und Bildern.

## Gut zu wissen

- **Mitspieler brauchen nichts.** Die Minimap läuft nur auf deinem PC und zeigt nur, was dein eigenes Spiel weiß. Als Gast in der
  Welt eines anderen sind manche Teile nicht geprüft und bleiben vielleicht aus (nur Rauch, keine Symbole).
- **Mitspieler und Pings werden nicht gezeichnet,** solange die Mod sie in den aktuellen Spielversionen nicht lesen kann. Die
  Einstellungen dafür gibt es schon.
- **Nach einem Spiel-Update** schalten sich Teile, die nicht mehr passen, selbst ab, und das Spiel läuft weiter. Das Protokoll nennt
  den Grund.
- **Der Grundriss** stammt aus Spiel-Build 27093864. Gebäude, Wasser und selbst Gegrabenes fehlen darin, und Überhänge wie
  Riesenbäume können auftauchen. Ein Keller kann als Höhle zählen: dann hilft `F7`.
- **Zurück aus der Höhle** dauert es am Hang neben dem Eingang etwa 4 bis 5 Sekunden. In Schluchten und offenen Ruinen, die tiefer
  als das Gelände ringsum liegen, sind es etwa 10 Sekunden, und nur, wenn du läufst. `F7` wechselt sofort.
- **Höhlenkarte zurücksetzen:** Beende das Spiel und lösche die Datei der Welt in `cave_trails`. Alle Server teilen sich
  normalerweise eine Karte. `cave_world_profiles` führt für jeden eine eigene, ist im Spiel aber noch nicht geprüft und darum aus.
- **Zusammen mit [Enshrouded Loot Magnet](https://github.com/yourShika/Enshrouded-Loot-Magnet):** Aktualisiere beide auf 2.0.0. Das
  Menü auf `F9` gehört nicht mehr zur Minimap.
- **Spielstände ändert sie nie.** Sie schreibt nur Zeilen ins Protokoll, deine Höhlenwege und, wenn du es einschaltest, eine
  Aufzeichnung für die Fehlersuche.

## Dokumentation

| Seite | Inhalt | Sprache |
| --- | --- | --- |
| [Einstellungen](docs/configuration.md) | alle Einstellungen, Platz, Größe und Tasten | Englisch |
| [Fehlersuche](docs/troubleshooting.md) | Fragen und Antworten, wo das Protokoll liegt, was seine Zeilen heißen | Englisch |
| [Verträglichkeit](docs/compatibility.md) | Spielversionen, Loader, andere Mods, Mehrspieler | Englisch |
| [Höhlenmodus für Spieler](docs/cave-map.md#für-spieler-höhlenmodus) | wie die Höhlenansicht funktioniert | Deutsch |
| [Selbst bauen](docs/building.md) | Bauen, Tests, Aufbau, neue Kartendaten nach einem Update | Englisch |
| [Änderungen](CHANGELOG.md) | was in jeder Version neu ist | Englisch |

**Probleme?** Das Protokoll ist mit Shroudtopia `shroudtopia.log` im Spielordner, mit dem Enshrouded Modloader
`esl\logs\esl-client.log`. Die Zeilen der Minimap beginnen mit `[Minimap]`. Hilft die Fehlersuche nicht, [melde den
Fehler](https://github.com/yourShika/Enshrouded-Minimap-Plus/issues/new/choose), gern auf Deutsch.

## Selbst bauen

Du brauchst Visual Studio 2022 mit „Desktopentwicklung mit C++“. Das Spiel ist dafür nicht nötig.

```powershell
git clone https://github.com/yourShika/Enshrouded-Minimap-Plus.git
cd Enshrouded-Minimap-Plus
powershell -ExecutionPolicy Bypass -File .\build-release.ps1 -Package   # beide Zips in dist\
```

Tests, Optionen und der Aufbau des Repositorys: [docs/building.md](docs/building.md).

## Dank

- **[elxokker](https://github.com/elxokker)**: die ursprüngliche [Enshrouded
  Minimap](https://github.com/elxokker/Enshrouded-minimap) mit der Minimap im Spiel, den Hooks, den Karten- und Symboldateien und
  dem klassischen Aussehen. Dieses Repository behält ihre Geschichte.
- **Nick Herks** ([Aerox912](https://github.com/Aerox912)): Mitspieler, Pings und Wegpunkte, das Spiegeln der Weltkarte,
  Todesmarker, die Korrektur der Kameraverfolgung und die Arbeit an einem robusteren Renderer samt Tests.
- **[yourShika](https://github.com/yourShika)**: Pergament-Renderer, Vulkan-Ebene, Anpassung an die Spielversionen von 2026, HDR10
  und die Höhlenkarte.
- **Keen Games**: Enshrouded und die Spieldaten, aus denen die Karte gezeichnet ist.
- Der Modloader **[Shroudtopia](https://github.com/s0t7x/shroudtopia)** (MIT-Lizenz); seine Schnittstellen-Header liegen in
  `include/`.
- Teile des Codes und der Dokumentation entstanden mit Hilfe von Claude (Anthropic).

## Lizenz

Der Quelltext steht unter der [MIT-Lizenz](LICENSE): Copyright (c) 2024 Miguel Oppermann (das ursprüngliche Projekt) und Copyright
(c) 2026 yourShika und Mitwirkende. Siehe [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md) (auf Englisch).

**Spieldaten.** Die Dateien in `assets/` und in den Zips, die aus dem Spiel stammen (Kartenbilder, Symbole, Ortsliste, Schleier- und
Höhendaten, die Grundrisse `embervale_caves.bin`), die Tabelle der Hallen in `src/rework/cave_halls_table.h` und
`tools/cavedata/halls_27093864.json` sind aus den Spieldateien von *Enshrouded* abgeleitet. Sie gehören Keen Games, fallen **nicht**
unter die MIT-Lizenz und liegen nur bei, damit die Mod mit dem Spiel zusammenarbeiten und dessen eigene Karte zeichnen kann. Auf
Wunsch des Rechteinhabers werden sie entfernt.

**Ein inoffizielles Fanprojekt,** nicht mit Keen Games verbunden und von Keen Games weder unterstützt noch gebilligt. Enshrouded ist
eine Marke ihrer Inhaber. Die Mod greift in das laufende Spiel ein: Nutzung auf eigene Gefahr. Sichere deine Welt und deinen
Charakter, und spiele damit allein oder auf deinem eigenen Server mit Leuten, die einverstanden sind. Melde Probleme, die mit Mods
auftreten, nicht an Keen Games.
