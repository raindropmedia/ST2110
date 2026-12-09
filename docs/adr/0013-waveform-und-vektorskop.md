# ADR 0013: Waveform, Vektorskop und Pegelprüfung aus den Originalwerten

- Status: vorgeschlagen (Entwurf; umgesetzt: Schritt 1 Kolorimetrie aus dem SDP, `src/core/Colorimetry`; Schritt 2
  Kern `src/core/VideoScope` mit Tests; Schritt 3 `src/core/ScopeMonitor`, `GET /api/scope`, Demo mit Störung
  „Pegelfehler“ und Tab „Waveform/Vektor“; Schritt 4 Paraden, RGB-Overlay und Zeilenwahl im Vorschaubild)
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
  - EBU R 103: R', G' oder B' außerhalb −5 % … 105 % (Gamut) und Y' außerhalb −1 % … 103 %; dazu kleinster und
    größter Y'-Wert in %.
- Tests (`tests/test_video_scope.cpp`): 75-%-Farbbalken für BT.709, BT.601 und BT.2020 gegen eine unabhängige
  Rechnung in `double` (Vektorziele, Y'- und R'G'B'-Pegel), gezielte Grenzverletzungen mit genauer Anzahl, voller
  Bereich und FULLPROTECT, Tiefen 8/10/12, gleiches Ergebnis aus RFC 4175, planar und UYVY, BGRA, Zeilenwahl,
  Verstärkung, Darstellung.

### Zwei Betriebsarten

- **Anzeige auf Anforderung**, wie die Vorschau: Nur solange die Oberfläche die Scopes abfragt (Abruf hält sie 3 s
  aktiv), höchstens mit der gewählten Rate (Vorgabe 5 Bilder/s, höchstens 10). Eigene Einstellungen und eigener
  Zeitplan, unabhängig von der Bildvorschau; fallen beide zusammen, nutzen sie denselben Rahmen.
- **Dauerprüfung** (abschaltbar, je Flow): Pegelprüfung mit fester, niedriger Rate (Vorgabe 1 Bild/s), auch ohne
  geöffnete Oberfläche. Ergebnisse in `FlowMonitor::snapshot()` (Abschnitt `video.levels`, Feldnamen mit Einheit,
  z. B. `gamutErrorPpm`), im JSON-Bericht und als Ereignis im Hub, wenn ein Grenzwert überschritten wird. Die
  Dauerprüfung erzeugt keine Histogramme.

### MTL-Pfad

- Der `PreviewWorker` berechnet die Scopes aus dem Rahmen, **bevor** er ihn zurückgibt; erst danach folgt die
  JPEG-Kodierung der Vorschau. Beschädigte Bilder (`ST_FRAME_STATUS_CORRUPTED`) werden nicht ausgewertet, aber gezählt.
- JPEG XS: Für Scopes wird in voller Auflösung dekodiert (ohne `proxy_mode`), sonst wäre die Auswertung wieder
  verkleinert. Die Dauerprüfung bei JPEG XS ist wegen des Dekodieraufwands zunächst aus.
- Weitere Pixelformate (4:2:0, 4:4:4, RGB, 8/12/16 Bit) brauchen einen Leser vom Transportformat in planare Ebenen;
  der `PixelPatternGenerator` (Gegenrichtung) dient als Vorlage und als Testquelle. Das ist ein eigener Schritt.

### NDI (ADR 0012)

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
  {1000}, Unterschwarz {20} und Rot außerhalb des Gamuts in drei Feldern bei 80 … 90 % der Bildhöhe,
  `drawLevelFaultsRfc4175`/`drawLevelFaultsUyvy8`). NDI-Flows der Demo werten ein UYVY-Testbild aus.
- Vorschau und Messbild der Demo zeigen dasselbe Bild: Die Generatoren im Transportformat übernehmen die Variante
  (Lage der Farbbalken) des Vorschau-Testbilds, und die Störfelder erscheinen auch in der Vorschau, so wie ein
  Monitor sie zeigt (`drawLevelFaultsRgb8`: Superweiß weiß, Unterschwarz schwarz, Rot begrenzt).
- Auch das saubere Testbild hat Gamutfehler: An den Kanten der Farbbalken teilen sich zwei Bildpunkte verschiedener
  Farbe ein Chromapaar (4:2:2), das ergibt je Zeile ein Paar außerhalb von −5 … 105 %. Echte Messgeräte zeigen das
  ebenso (deshalb der Tiefpass in EBU R 103, siehe offene Fragen).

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
- Dauerprüfung kostet Rechenzeit auch ohne Betrachter; deshalb abschaltbar und mit niedriger Rate.
- Abgleich: EBU LIST hat keine Scopes; geprüft wird gegen ein Referenzgerät (QxL, PRISM oder SDI-Messgerät über ein
  Gateway) mit Farbbalken und einem Bild mit bekannten Grenzverletzungen; Ergebnis in `docs/MESSUNGEN.md`.
- Offene Fragen:
  - Zählweise der Gamut-Verletzung: je Pixel (wie hier) oder mit Filter gegen Überschwinger an Kanten
    (EBU R 103 empfiehlt einen Tiefpass; Geräte unterscheiden sich).
  - Grenzwerte für Ereignisse (Anteil, Dauer) und ob sie je Flow einstellbar sein sollen.
  - Darstellung als eigener Tab oder in der Ansicht „Bild“ neben der Vorschau.

## Umsetzungsreihenfolge

1. Kolorimetrie aus dem SDP (`Sdp`, `FlowConfig`, Anzeige, Test).
2. `VideoScope` in `core/` mit Tests gegen Farbbalken und gezielte Grenzverletzungen.
3. Demo und Oberfläche: Luma-Waveform und Vektorskop.
4. Paraden, Overlay, Zeilenwahl.
5. Dauerprüfung in Snapshot, Bericht und Ereignissen.
6. MTL-Pfad, Messung des Aufwands auf der E830, Abgleich mit einem Referenzgerät.
7. Leser für weitere Pixelformate, JPEG XS in voller Auflösung, NDI mit 16 Bit (P216/PA16).
