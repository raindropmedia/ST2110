# ADR 0013: Waveform, Vektorskop und Pegelprüfung aus den Originalwerten

- Status: vorgeschlagen (Entwurf; umgesetzt: Schritt 1 Kolorimetrie aus dem SDP, `src/core/Colorimetry`; Schritt 2
  Kern `src/core/VideoScope` mit Tests; Schritt 3 `src/core/ScopeMonitor`, `GET /api/scope`, Demo mit Störung
  „Pegelfehler“ und Tab „Waveform/Vektor“; Schritt 4 Paraden, RGB-Overlay und Zeilenwahl im Vorschaubild;
  Schritt 5 Dauerprüfung `src/core/LevelCheck`, `LevelCheckPool`, in Snapshot, Bericht, Ereignissen und Demo;
  Schritt 6 ohne Hardware: `src/core/FrameCheck`, Anbindung von MTL und NDI, gegen die Header gebaut; Messung auf
  der E830 und Abgleich mit einem Referenzgerät stehen aus)
- Datum: 2026-12-07

## Kontext

Neben der Timing-Messung soll der Messplatz den Bildinhalt beurteilen können wie ein klassisches
SDI-Messgerät (Telestream PRISM, Phabrix QxL, Röhren-Waveform/Vektorskop): Waveform für Luma und RGB, Vektorskop
und eine Prüfung auf unzulässige Pegel und Farben (Gamut). In der Lehre gehören Waveform und Vektorskop zum Grundstock;
im Studio fallen damit falsch eingestellte Kameras, vertauschte Bereiche (Narrow/Full) und falsche Kolorimetrie auf.

Die vorhandene Vorschau (ADR 0006) ist dafür ungeeignet: Sie verkleinert durch Auslassen von Pixeln, rechnet auf 8 Bit RGB
um und überträgt JPEG. Einzelne unzulässige Pixel fallen dabei heraus, Pegel werden gerundet, die Farbumrechnung ist
fest BT.709 mit begrenztem Bereich.

Ausgangslage im Code:

- `PreviewWorker` (`src/mtl/MtlSource.cpp`) bekommt bei angeforderter Vorschau einen vollständigen MTL-Rahmen, wandelt
  ihn und gibt ihn danach an MTL zurück (`framebuff_cnt = 4`).
- Bei ST 2110-20 wandelt die Vorschau nur YCbCr 4:2:2 10 Bit (ADR 0009); die übrigen 15 Pixelformate haben keine Vorschau.
- Bei JPEG XS (ADR 0010) dekodiert der Worker mit `proxy_mode` in verringerter Auflösung.
- `Sdp` wertet `colorimetry`, `RANGE` und `TCS` nicht aus.

## Entscheidung

### Messgrundlage

- Waveform, Vektorskop und Pegelprüfung rechnen aus den **Originalwerten** des Rahmens (Y'CbCr bzw. R'G'B' in der
  Bittiefe des Flows), über **alle Pixel** eines Bildes, ohne Auslassen. Bei Halbbildern zählen beide Halbbilder
  eines Bildes; optional kann ein Halbbild gewählt werden.
- Die Umrechnung zwischen Y'CbCr und R'G'B' richtet sich nach der Kolorimetrie aus dem SDP (`colorimetry=BT601|BT709|
  BT2020|BT2100`, `RANGE=NARROW|FULL|FULLPROTECT`, `TCS=SDR|PQ|HLG|…`). Diese Angaben werden zuerst in `Sdp` und
  `FlowConfig` übernommen (mit Test) und in der Oberfläche je Flow angezeigt; fehlen sie, gilt BT.709, Narrow, SDR,
  und die Oberfläche weist auf die Annahme hin.

### Kern ohne MTL (`src/core/`)

- `analyzeScope` in `src/core/VideoScope`, ohne MTL testbar. Eingänge: RFC-4175-Rahmen (4:2:2, 10 Bit), planare Ebenen
  (16-Bit-Wörter: Y'CbCr 4:2:2 und 4:4:4, R'G'B', 8 … 16 Bit; für JPEG XS und spätere Leser weiterer Pixelformate)
  sowie die NDI-Formate UYVY und BGRA (8 Bit). Alle Komponenten liegen auf einer gemeinsamen Skala (10-Bit-Codes im
  begrenzten Bereich), Signale im vollen Bereich und andere Tiefen erscheinen dadurch auf demselben Raster.
  Matrix: BT.601, BT.709, BT.2020 (auch für BT2100); andere Farbräume rechnen mit BT.709 und melden das.
- Ergebnisse als 2D-Histogramme (Zähler je Bin), daraus ein Intensitätsbild mit 8 Bit (logarithmisch skaliert,
  damit Einzelpixel sichtbar bleiben, entsprechend dem Nachleuchten am Röhrengerät):
  - **Waveform:** Spalte × Pegel, z. B. 960 Spalten × 1024 Pegelstufen (volle 10-Bit-Auflösung; 12/16 Bit werden auf
    1024 Stufen abgebildet). Betriebsarten: Luma (Y'), YCbCr-Parade, RGB-Parade, RGB-Overlay. Optional
    **Zeilenwahl** (eine Zeile wie an der klassischen Waveform, Markierung in der Vorschau).
  - **Vektorskop:** Cb × Cr, z. B. 512 × 512 Bins, Verstärkung ×1 und ×5.
- **Pegelprüfung** (`LevelStats`, Bildpunkte je Prüfung, über das ganze Bild unabhängig von der Zeilenwahl):
  - NARROW: Luma außerhalb 64–940, Chroma außerhalb 64–960 bei 10 Bit (andere Tiefen skaliert), bei R'G'B' jede
    Komponente außerhalb 64–940;
  - NARROW und FULLPROTECT: belegte Sperrwerte (bei 10 Bit 0–3 und 1020–1023) als eigener Zähler;
  - EBU R 103 v3.0 (2020), bevorzugter Bereich: R', G' oder B' (Gamut) bzw. Y' außerhalb der Codes 20 … 984 bei
    10 Bit (8 Bit 5 … 246, 12 Bit 80 … 3936; rund −5 … 105 %), die Grenzwerte selbst sind zulässig; dazu kleinster
    und größter Y'-Wert in %. Die frühere eigene Grenze für Y' (−1 … 103 %) stammt aus Version 1.1 für analoge
    Signale; Version 2.0 hat die getrennte Behandlung von Y' und R'G'B' aufgehoben. Der Entwurf dieses ADR und
    Schritt 2 benutzten noch die alte Grenze; Schritt 5 hat sie ersetzt.
- Tests (`tests/test_video_scope.cpp`): 75-%-Farbbalken für BT.709, BT.601 und BT.2020 gegen eine unabhängige
  Rechnung in `double` (Vektorziele, Y'- und R'G'B'-Pegel), gezielte Grenzverletzungen mit genauer Anzahl, voller
  Bereich und FULLPROTECT, Tiefen 8/10/12, gleiches Ergebnis aus RFC 4175, planar und UYVY, BGRA, Zeilenwahl,
  Verstärkung, Darstellung.

### Zwei Betriebsarten

- **Anzeige auf Anforderung**, wie die Vorschau: Nur solange die Oberfläche die Scopes abfragt (Abruf hält sie 3 s
  aktiv), höchstens mit der gewählten Rate (Vorgabe 5 Bilder/s, höchstens 10). Eigene Einstellungen und eigener
  Zeitplan, unabhängig von der Bildvorschau; fallen beide zusammen, nutzen sie denselben Rahmen.
- **Dauerprüfung** (Schritt 5): Pegelprüfung ohne Histogramme, auch ohne geöffnete Oberfläche, so dicht wie die
  Rechenzeit erlaubt (Entscheidung vom 2026-12-09, siehe unten).

### Dauerprüfung und Urteil nach EBU R 103

- **Zwei Ebenen:** Die Rohwerte (`LevelStats`, jeder Bildpunkt ohne Filter) bleiben zur Diagnose und lösen keine
  Ereignisse aus. Das **Urteil je Bild** folgt EBU R 103: Gamut bzw. Y' gilt als verletzt, wenn die Fehlerfläche
  **mehr als 1 %** der aktiven Bildfläche beträgt („Measuring equipment should indicate an Out-of-Gamut occurrence
  only after the error exceeds 1 % of an integrated area of the active image“, R 103 v2.0, auch in v1.1). Damit
  bleiben Kantenfehler der Unterabtastung (beim Testbild unter 0,1 %) ohne Urteil.
- **Sperrwerte** (10 Bit 0–3 und 1020–1023, NARROW und FULLPROTECT) gelten **ab einem Bildpunkt** als Fehler: Sie
  lassen sich nicht nach SDI wandeln (Studio-Gateway).
- **Nennbereich** (16 … 235 bzw. 240) nur als Anzeige: R 103 lässt Werte bis 20 … 984 zu.
- **Ereignisse** mit Mindestdauer gegen Flattern (Vorgabe 2 s): Gamut und Y' beginnen, wenn die Verletzung in allen
  geprüften Bildern über 2 s anhält (Stufe „warn“), Sperrwerte sofort mit dem ersten Bild (Stufe „error“); alle
  enden nach 2 s ohne Verletzung (Stufe „info“).
- **Takt:** jedes Bild, soweit die Rechenzeit reicht. Ein gemeinsamer Satz Arbeitsthreads für alle Flows (Vorgabe 2,
  `--level-threads`); sind alle belegt, wird das Bild übersprungen und gezählt (`skippedFrames`), die erreichte Rate
  steht im Snapshot. Eine feste Rate (`--level-check <bilder/s>`) begrenzt den Aufwand, `--level-check off` schaltet
  ab. Eine einzelne Verletzung kann dadurch bei Ausdünnung übersehen werden; Oberfläche und Bericht nennen deshalb
  geprüfte und übersprungene Bilder. Mehr Kerne bzw. ein stärkerer Messrechner erhöhen die Dichte ohne Änderung.
  Damit ein Flow nicht alle Threads belegt, darf jeder höchstens ⌈Threads / aktive Flows⌉ Prüfungen zugleich laufen
  haben (in der Demo bekam der Zeilensprung-Flow sonst 14 von 1242 Bildern). Unter Linux laufen die Threads mit
  nice 10: Die Prüfung nimmt sich nur übrige Rechenzeit (ohne das meldete der NDI-Demosender auf 4 Kernen
  verspätete Bilder).
- **Grenzwerte** zunächst für alle Flows (`--level-area-pct`, `--level-min-sec`); eigene Werte je Flow erst bei Bedarf.
- **Kein Tiefpass** vorerst: R 103 v1.1 nennt ein Filter (nominell 1 MHz, analog), die Geräte setzen das
  unterschiedlich um. Ein Filter kommt als abschaltbare Option erst nach dem Abgleich mit einem Referenzgerät
  (Schritt 6), sonst wären die Zahlen mit nichts vergleichbar.
- **Ausgabe:** `levelCheck` im Snapshot des Flows (Video und NDI): Grenzwerte, geprüfte und übersprungene Bilder,
  erreichte Rate, letztes Bild, je Prüfung Zustand, Bilder mit Verletzung, größte Fläche und Zeit der letzten
  Verletzung; dasselbe als Intervall- und Gesamtwert im JSON-Bericht.
- **MTL-Pfad (Schritt 6):** Der Rahmen wird für die Prüfung kopiert und sofort an MTL zurückgegeben (UHD: 26 ms
  Prüfung je Bild wären bei `framebuff_cnt = 4` zu lang).

### MTL-Pfad

- **Ein Weg für Messbild und Dauerprüfung** (`submitFrameCheck`, `src/core/FrameCheck`): Der Rückruf von MTL
  entscheidet nur (Messbild reserviert über `ScopeMonitor::claim`, Dauerprüfung über `levelCheckStart`) und gibt
  den Rahmen an den Pool; ist kein Thread frei, geht er sofort zurück und das Bild zählt als ausgelassen. Die
  Aufgabe kopiert den Rahmen, gibt ihn sofort mit `st20_rx_put_framebuff` zurück (wie der `PreviewWorker`, aus einem
  anderen Thread) und wertet die Kopie aus. Ein fälliges Messbild liefert zugleich die Pegelzähler der
  Dauerprüfung. Der Pool hat auch mit `--level-check off` mindestens einen Thread, weil die Messbilder ihn nutzen.
  (Der ursprüngliche Plan, die Scopes im `PreviewWorker` zu rechnen, hätte den Rahmen für die ganze Auswertung
  gehalten.)
- **Puffer:** `framebuff_cnt` 6 statt 4 je Videositzung (einer im Empfang, einer beim `PreviewWorker`, bis zu drei
  im Pool für die Dauer der Kopie, `FrameCheckGate`); bei UHD 4:2:2 10 Bit kostet das je Flow rund 40 MB
  Hugepages mehr (6 × 20,7 MB). `free()` schließt das Gate und wartet, bis keine Aufgabe mehr einen Rahmen hält.
- Die Vorschau hat Vorrang: Nimmt der `PreviewWorker` ein Bild, wird es nicht geprüft (höchstens ein Bild je
  Vorschaubild). Beschädigte Bilder (`ST_FRAME_STATUS_CORRUPTED`) werden nicht geprüft: Fehlende Pakete erschienen
  sonst als Pegelfehler. Halbbilder werden einzeln geprüft (Zeilen aus der Rahmengröße).
- Der Rückruf legt je geprüftem Bild zwei kleine `std::function` an und sperrt Pool und Monitor kurz; das ist auf
  der E830 zu messen (Schritt 6, `docs/MESSUNGEN.md`).
- JPEG XS: Für Scopes wird in voller Auflösung dekodiert (ohne `proxy_mode`), sonst wäre die Auswertung wieder
  verkleinert. Die Dauerprüfung bei JPEG XS ist wegen des Dekodieraufwands zunächst aus.
- Weitere Pixelformate (4:2:0, 4:4:4, RGB, 8/12/16 Bit) brauchen einen Leser vom Transportformat in planare Ebenen;
  der `PixelPatternGenerator` (Gegenrichtung) dient als Vorlage und als Testquelle. Das ist ein eigener Schritt.

### NDI (ADR 0012)

- Messbild und Dauerprüfung über `submitFrameCheck` wie bei MTL, aber mit Kopie im Empfangsthread: Die
  Dokumentation des SDK sagt nicht, ob `NDIlib_recv_free_video_v2` auf einem anderen Thread erlaubt ist. Kopiert
  wird nur, wenn der Pool die Aufgabe annehmen wird (`LevelCheckPool::wouldAccept`); danach gibt der Empfangsthread
  das Bild wie gewohnt frei.
- NDI liefert keine Pakete, sondern vom SDK dekodierte Bilder. Die Scopes zeigen deshalb das Bild **nach dem
  NDI-Codec** (SpeedHQ bzw. NDI|HX), nicht das Transportsignal. Das ist dasselbe, was ein NDI-Messgerät sieht.
- Eingänge: UYVY mit 8 Bit und BGRA (so bestellt der Empfänger, `NDIlib_recv_color_format_UYVY_BGRA`). Quellen mit
  höherer Tiefe kommen damit auf 8 Bit gerundet an; ein Leser für die 16-Bit-Formate des SDK (P216/PA16) ist ein
  späterer Schritt, ebenso die Frage, ob der Empfänger sie dafür bestellen soll (zu prüfen am echten SDK).
- NDI hat keine SDP. Die Farbangaben folgen der Dokumentation des SDK: Y'CbCr bis 720 × 576 BT.601, bis 1920 × 1080
  BT.709, darüber BT.2020 (`ndiColorInfo`). UYVY gilt als begrenzter Bereich (angenommen, nicht dokumentiert
  gefunden), BGRA als voller Bereich. HDR-Angaben in den Metadaten des Senders werden noch nicht gelesen.
- Der NDI-Empfänger läuft in einem eigenen Thread (kein Datenpfad wie bei MTL). Die Auswertung läuft dort auf
  Anforderung; der Rahmen wird danach an das SDK zurückgegeben. Staut sich dadurch die Warteschlange des SDK, ist die
  Auswertung in einen eigenen Thread mit Kopie zu verlegen.

### Web-Oberfläche

- Neuer Endpunkt `GET /api/scope?flow=v1&views=luma,vector&line=n&gain=1|5&fps=n&after=n` (Ansichten `luma`,
  `ycbcrParade`, `rgbParade`, `rgbOverlay`, `vector`; mehrere in einer Antwort, damit Waveform und Vektorskop zum
  selben Bild gehören) mit Long Polling wie `/api/preview/video`. Antwort: die Intensitätsbilder als rohe 8-Bit-Werte
  hintereinander, keine Kompression; Größe, Lage im Körper, Bildnummer, Kolorimetrie, Matrix und Zähler der
  Pegelprüfung als JSON in der Kopfzeile `X-Scope-Info`. Luma 960 × 512 und Vektor 512 × 512 sind zusammen rund
  750 kB je Messbild; 409, wenn die Quelle für den Flow keine Messbilder liefert (bisher MTL und Pixelformate außer
  YCbCr-4:2:2 10 Bit).
- Die **Graticule** zeichnet der Browser selbst in den Canvas (scharf bei jeder Größe): Waveform in % und mV
  (0 mV/0 %, 700 mV/100 %, Linien bei den Grenzen von Narrow und EBU R 103), Vektorskop mit den Zielfeldern der
  Farbbalken für 75 % und 100 % passend zur Kolorimetrie und der Hauttonlinie. Spur grün bzw. R/G/B in der Parade.
- Eigener Tab „Waveform/Vektor“: Luma-Waveform, Y′CbCr-Parade, RGB-Parade und RGB-Overlay (Raster je
  Darstellung: Y′-Grenzen −1/103 %, R′G′B′-Grenzen −5/105 %, Cb/Cr mit Mittellinie und ±350 mV), Vektorskop ×1/×5,
  1/5/10 Messbilder/s, Tabelle der Pegelprüfung und Farbangaben.
- Zeilenwahl: kleines Vorschaubild (480 Bildpunkte, 1 Bild/s über `/api/preview/video`) mit Markierung der Zeile;
  Klick, Schieber oder Zahl wählt sie. Gezählt wird ab 1 in den Zeilen des Speichers (bei Zeilensprung im Halbbild),
  die Markierung liegt anteilig im Vollbild. Die Pegelprüfung gilt weiter für das ganze Bild.
- Endpunkt im Kommentar von `WebServer.h` und in der README-Tabelle.

### Demo

- `DemoSource` liefert die Scopes aus seinem Testbild im Transportformat (nicht aus dem RGB-Vorschaubild), damit
  Demo und Hardware denselben Code nutzen; die Störung „Pegelfehler“ setzt gezielt unzulässige Werte (Superweiß
  {1000}, Unterschwarz {10} und Rot außerhalb des Gamuts in drei Feldern bei 80 … 90 % der Bildhöhe,
  `drawLevelFaultsRfc4175`/`drawLevelFaultsUyvy8`). NDI-Flows der Demo werten ein UYVY-Testbild aus.
- Vorschau und Messbild der Demo zeigen dasselbe Bild: Die Generatoren im Transportformat übernehmen die Variante
  (Lage der Farbbalken) des Vorschau-Testbilds, und die Störfelder erscheinen auch in der Vorschau, so wie ein
  Monitor sie zeigt (`drawLevelFaultsRgb8`: Superweiß weiß, Unterschwarz schwarz, Rot begrenzt).
- Auch das saubere Testbild hat Gamutfehler: An den Kanten der Farbbalken teilen sich zwei Bildpunkte verschiedener
  Farbe ein Chromapaar (4:2:2), das ergibt je Zeile ein Paar außerhalb von −5 … 105 %. Echte Messgeräte zeigen das
  ebenso; das Urteil der Dauerprüfung blendet es über die Flächenschwelle aus.

## Begründung

- Nur die Originalwerte erlauben eine Pegel- und Gamut-Aussage; ein verkleinertes 8-Bit-Bild würde genau die Fehler
  verbergen, die das Messgerät finden soll.
- Histogramme im Programm statt Rohdaten im Browser: Ein Bild 1080p 4:2:2 10 Bit sind rund 5 MB; das Histogramm
  ist kleiner, unabhängig von der Bildgröße und verlangt im Browser nur das Einfärben.
- Graticule im Browser: hängt nur von Kolorimetrie und Betriebsart ab, bleibt bei jeder Bildschirmgröße scharf und
  kostet im Programm nichts.
- Die Dauerprüfung macht aus der Anzeige einen Messwert, der in Berichten und Ereignissen erscheint, wie die
  Timing-Werte nach ST 2110-21.
- Die Wiederverwendung von `PreviewWorker` und Abruf auf Anforderung hält den Datenpfad von MTL frei (ADR 0006).

## Alternativen

- **Scopes aus dem Vorschaubild (RGB 8 Bit, verkleinert):** einfach, aber für Messungen falsch (siehe Kontext).
  Verworfen.
- **Rohdaten an den Browser und Auswertung in JavaScript/WebGL:** flexibel bei der Darstellung, aber Megabytes je
  Bild über das Netz und eine zweite, schwer testbare Umsetzung der Formeln. Verworfen.
- **GPU (z. B. über Vulkan/OpenCL):** schneller, aber neue Abhängigkeit und Treiber auf dem Messrechner. Erst wenn
  die Messung zeigt, dass ein Kern nicht reicht.
- **Unterabtastung (jede zweite Zeile/Spalte):** spart Zeit, übersieht aber einzelne Pixel. Höchstens als Option
  für die Anzeige bei UHD, nie für die Pegelprüfung.

## Folgen

- Der Rahmen bleibt länger beim Worker. Gemessen am Kern (`-O2`, ein Kern, Cloud-Xeon 2,3 GHz; die Vorschau-Umrechnung
  aus ADR 0006 braucht dort 7,5 ms gegen 7,4 ms auf dem Messrechner, die Maschinen sind also vergleichbar), Testbild
  RFC 4175 4:2:2 10 Bit:

  | Auswertung | 1920 × 1080 | 3840 × 2160 |
  | --- | --- | --- |
  | nur Pegelprüfung (Dauerprüfung) | 6,6 ms | 26 ms |
  | Luma-Waveform und Vektorskop | 17 ms | 67 ms |
  | alle sechs Waveforms und Vektorskop | 34 ms | 136 ms |
  | Darstellung als Intensitätsbild | 1–4 ms | 1–4 ms |

  Das Testbild besteht aus großen gleichfarbigen Flächen; echte Bilder verteilen die Zähler weiter und dürften beim
  Sammeln langsamer sein. Die Umsetzung fasst je Chromapaar alles zusammen, was nicht von Y' abhängt (Matrix, Grenzen
  für Y' aus dem RGB-Gamut), und prüft die Codes über Tabellen. Offen: ob `framebuff_cnt = 4` reicht, besonders
  bei UHD (ein Rahmen bis rund 70 ms beim Worker) und mehreren Flows; sonst eigener Worker-Thread je Flow oder Kopie
  des Rahmens. Die Oberfläche fordert immer nur die Komponenten der gezeigten Ansicht an.
- Kolorimetrie aus dem SDP wird Voraussetzung; sie nützt auch der Vorschau (richtige Farben bei BT.2020/Full Range)
  und dem Testsender (SDP-Angaben).
- HDR (PQ, HLG) bekommt zunächst nur die Code-Wert-Skala; eine Skala in cd/m² bzw. %-HLG ist ein späterer Schritt.
- Dauerprüfung kostet Rechenzeit auch ohne Betrachter: 1080p50 rund ein Drittel eines Kerns je Flow, UHD50 mehr als
  ein Kern; deshalb Arbeitsthreads, Ausdünnung mit Zähler und feste Rate als Option.
- Abgleich: EBU LIST hat keine Scopes; geprüft wird gegen ein Referenzgerät (QxL, PRISM oder SDI-Messgerät über ein
  Gateway) mit Farbbalken und einem Bild mit bekannten Grenzverletzungen; Ergebnis in `docs/MESSUNGEN.md`.
- Offene Fragen:
  - Tiefpass gegen Überschwinger an Kanten: nach dem Abgleich mit einem Referenzgerät entscheiden (siehe oben).
  - Grenzen für HDR (PQ, HLG) und den vollen Bereich: R 103 v3.0 nennt für Dateien mit vollem Bereich die Codes
    0 … 1023; geprüft wird dort bisher nur der Gamut in %.

## Umsetzungsreihenfolge

1. Kolorimetrie aus dem SDP (`Sdp`, `FlowConfig`, Anzeige, Test).
2. `VideoScope` in `core/` mit Tests gegen Farbbalken und gezielte Grenzverletzungen.
3. Demo und Oberfläche: Luma-Waveform und Vektorskop.
4. Paraden, Overlay, Zeilenwahl.
5. Dauerprüfung in Snapshot, Bericht und Ereignissen.
6. MTL-Pfad, Messung des Aufwands auf der E830, Abgleich mit einem Referenzgerät.
7. Leser für weitere Pixelformate, JPEG XS in voller Auflösung, NDI mit 16 Bit (P216/PA16).
