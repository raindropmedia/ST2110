# Messungen

Jede Messung mit Datum, Aufbau und Versionen festhalten. Rohdaten (`*.jsonl`) gehören nach
`config/local/` und nicht ins Repository; hier nur Ergebnis und Bewertung.

## Vorlage

| Feld | Wert |
| --- | --- |
| Datum | |
| Rechner, CPU, isolierte Kerne | |
| Karte, PCI-ID, Firmware (NVM), ice-Treiber | |
| MTL-Version, DPDK-Version | |
| Port-Betrieb | PF / VF |
| PTP | Grandmaster, Switch, Domäne, Abstand zum Master |
| Sender | Gerät, Firmware, Pacing laut Hersteller |
| Format | z. B. 1920x1080p50, 10 Bit 4:2:2, Payload-Typ |
| Ergebnis st20-timing | Urteil, Cinst max, VRX max, FPT, Latenz |
| Abgleich EBU LIST | Werte aus dem Mitschnitt |
| Bewertung | |

## Ergebnisse

Noch keine Messungen von Strömen. Beobachtungen beim Einrichten (2026-11-23, i7-4790, E830-L, Ubuntu 26.04.1,
Kernel 7.0, MTL v26.09, DPDK 26.07, Switch MikroTik CRS309 ohne PTP-Funktion, Grandmaster ST 2059-2, Domäne 127):

- **PTP im Betrieb:** `ptp4l` am Kernel-Port: 20–30 ns rms, Laufzeit rund 5 µs. Mit MTL streut die Korrektur
  je Sync um ±1,0–1,4 µs (`correct_delta` −1357 … +1454 ns auf beiden Ports) und liegt oft knapp über der
  Einrastschwelle von 1000 ns. Der erste Sync stellt die Uhr um 37 s (UTC → TAI); das zählt als Zeitsprung.
- **Erste Messung der Kette Sender → Switch → Empfänger (2026-11-23, 17:14, MTL mit Patch 2, `--lcores 2,3`):**
  Testbild 1920x1080p50 (YCbCr 4:2:2, 10 Bit) und drei Töne (L24, 1 ms) von Port 1 auf Port 0 über den CRS309,
  Sender und Empfänger in einer MTL-Instanz. Im 10-s-Fenster:

  | Strom | gesendet | empfangen |
  | --- | --- | --- |
  | Video | 2 057 464 Pakete, 50,0000 Bilder/s, 2178 Mbit/s | 2 057 456 Pakete, 50,0005 Bilder/s |
  | Ton ×3 | je 10 000 Pakete, 100,001 Blöcke/s | je 10 000 Pakete |

  Keine Verluste in den Zählern von MTL (Paketzahlen gleich bis auf die Fensterkante, `drop 0`, `epoch drop` nur
  beim Start). Der Sender gibt zusätzlich rund 3,3 % Füllpakete ab (`pkts burst` 2 125 962 gegenüber 2 057 464
  Videopaketen; `DEV(1)` 2262 gegenüber `DEV(0)` 2190 Mbit/s); der Switch gibt sie nicht weiter. CPU: Scheduler-Kern
  `avg loop` 381 ns bei 7 Tasklets, Video-Empfang „cpu busy“ 2,7 %.
- **Video-Timing mit anderem Pacing: Sender „narrow“ (2026-11-23, 17:3x, 1920x1080p50; Pacing TSN über
  `--tx-pacing tsn`, bestätigt im MTL-Log: `mt_dev_create(1), feature 0xf6, tx pacing tsn` und `pacing way: tsn`):** Urteil von MTL **narrow**.
  IPT (n = 5,58 Mio.) p50 4,66 µs, p99 5,03 µs, max 14,2 µs, ein schmaler Gipfel bei TRS (4,67 µs); Cinst max 1 Paket
  (Grenze 4); VRX p50 3,5, max 4 Pakete (Grenze 8); FPT 751,6 µs (TR_OFFSET 764 µs); Latenz 7,2 µs; RTP-Offset 67 Ticks
  (Grenze 70); keine Verluste, keine beschädigten Bilder (3157 Bilder). Paketprofil: konstant rund 17 µs (≈ 3,6
  Pakete) vor Soll, ohne Sägezahn und ohne schnellen Abschnitt am Bildanfang; das passt zum geplanten Vorlauf von
  4 Paketen (`narrow − (bulk − 1)`, MTL). Ratenbegrenzung gegen TSN auf derselben Karte, gleiche Strecke:
  VRX max 16 gegen 4, Cinst max 12 gegen 1.
  Die Zahlen gehen auf (MTL-Log `tv_init_pacing`: TRS 4665,9 ns, TR_OFFSET 764 444 ns, Vorlauf `vrx 5`): Der Sender
  startet 5 Paketzeiten (23,3 µs) vor TR_OFFSET, der RTP-Zeitstempel trägt diesen Sendezeitpunkt (764,4 − 23,3 =
  741,1 µs ≈ 66,7 Ticks, gemessen RTP-Offset 67). Latenz = FPT − RTP-Zeit = 7,2 µs ist die Laufzeit Sender → Empfänger.
  Erwartetes VRX = Vorlauf − Laufzeit/TRS = 5 − 7,2/4,666 = 3,46 Pakete, gemessen p50 3,5; erwarteter Vorsprung
  23,3 − 7,2 = 16,1 µs, gemessen rund 17 µs. Die negativen VRX-Werte um −30 aus dem Lauf mit Ratenbegrenzung kamen nicht
  wieder.
- **Weitere Formate mit TSN-Pacing (2026-11-23, Oberfläche, jeweils „narrow“, keine Verluste, keine beschädigten Bilder):**

  | Format | IPT p50 / p99 | VRX min/max | FPT | Latenz | RTP-Offset |
  | --- | --- | --- | --- | --- | --- |
  | 1920x1080p50 | 4,66 / 5,03 µs | 1 / 3 | 751,6 µs | 7,2 µs | 67 |
  | 1920x1080p59.94 | 3,89 / 5,20 µs | 2 / 4 | 623,6 µs | 1,4 µs | 56 |
  | 1920x1080p100 | 2,31 / 3,13 µs | 6 / 9 | 362,2 µs | 6,7 µs | 32 |
  | 1920x1080i50 | 9,33 / 10,94 µs | 4 / 5 | 739,8 µs | 6,5 µs | 66 |
  | 1280x720p50 | 10,49 / 12,09 µs | 5 / 5 | 695,8 µs | 6,9 µs | 62 |

  Die IPT-Mediane entsprechen dem jeweiligen TRS (4,67; 3,89; 2,33; 9,33; 10,50 µs). Bei 1080i50 und 720p50 gilt die
  Beziehung VRX ≈ Vorlauf − Laufzeit/TRS weiter (1080i50: 5 − 6,5/9,33 = 4,3, gemessen 4 bis 5). Bei 1080p59.94 liegt die
  Latenz mit 1,4 µs unter den übrigen (6,5 bis 7,2 µs): Der RTP-Zeitstempel zählt in 90-kHz-Ticks (11,1 µs), bei
  59,94 Hz wechselt der Bildabstand zwischen 1501 und 1502 Ticks, die aus dem Zeitstempel berechnete Latenz
  hat damit je Bild eine Rundung bis 11 µs. Latenzwerte sind also nur im Mittel über viele Bilder aussagekräftig.
- **Zeitbasen von Sender und Empfänger um 214 Bilder verschoben (2026-11-23, Sender t1, 1080p50, Urteil „failed“, ohne
  Ursache gefunden):** Der Strom selbst war gesund (IPT p50/p99 4,66 / 5,31 µs, 2452 Bilder, 0 Verluste, 0 beschädigt),
  aber RTP-Offset −385133, FPT 15,77 ms, VRX −3214 / −3215 und Latenz −2 147 483,6 µs (die int32-Grenze von MTL). Das
  rechnet sich: −385133 = 67 − 214 × 1800 Ticks, d. h. der Teilbildanteil (67 Ticks = 0,74 ms) stimmt, die RTP-Zeit
  liegt aber genau 214 Bilder (4,28 s) vor der Ankunftszeit. FPT 15,77 ms ist der int32-Überlauf von −4,28 s (2³² ns −
  4,279 s ≈ 15,7 ms) und VRX −3214 der Quotient aus 15 ms und TRS (4,666 µs): beides sind Folgen, keine Messwerte. Ein
  gleichzeitig laufender zweiter Videosender (t3, 1080p100) im selben Prozess war einwandfrei. Der Monitor meldet diesen Fall
  jetzt als Ereignis („RTP-Zeitstempel und Ankunftszeit weichen um mehr als 2 s ab“).
- **Video-Timing des Testsenders am Empfänger (2026-11-23, 17:20, Oberfläche, 1920x1080p50, Pacing: Ratenbegrenzung):**
  Urteil von MTL **wide**, nicht narrow. IPT (n = 17,0 Mio.) p50 4,14 µs, p99 6,33 µs, max 16,9 µs bei TRS rund 4,7 µs
  (mehrere Gipfel, der Sender liegt im Mittel über der Rate und gleicht mit Pausen aus). Cinst p50 0,5, p99 8,8,
  max 12 Pakete (narrow-Grenze rund 4). VRX p50 15,6, p99 16,9, max 16 Pakete (narrow-Grenze 8, wide 720).
  FPT rund 760 µs, also TR_OFFSET (≈ 764 µs bei 1080p50); Latenz nahe 0 auf der 800-µs-Skala (wenige µs).
  Paketprofil: Die Pakete treffen etwa 72 µs (≈ 15 Paketzeiten) vor „TR_OFFSET + i·TRS“ ein, erst in einem schnellen
  Abschnitt am Bildanfang (rund 100 Pakete mit IPT unter TRS; Cinst fällt von 12 auf 0), danach als Sägezahn mit
  7 µs Hub und einer Periode von etwa 300 bis 350 Paketen (≈ 1,5 ms; wohl der Takt des Ratenbegrenzers). MTL
  rechnet den Vorlauf des Senders auf `narrow − 4` = 4 Pakete, gemessen sind 15: die Ratenbegrenzung der Karte
  sendet zu Beginn zu viel auf einmal. Das ist ein Merkmal des Senders (E830-L, Rate-Limit-Pacing), nicht der
  Messung: Der Empfänger bewertet richtig. Zu prüfen: `start-vrx=0` bzw. 1 bis 2 im Testsender und
  `--tx-pacing tsn` (Launch-Time).
  Einzelne VRX-Werte um −30 im Histogramm (Ursache offen, vermutlich das erste Bild nach dem Start).
- **PTP unter Last, zwei Ports gleichzeitig (17:20):** Port 0 (empfängt das Video): Korrektur 850 bis 1924 ns, Pfadlaufzeit
  5045 bis 5607 ns; Port 1 (sendet nur): Korrektur 1353 bis 1927 ns, Laufzeit 5046 bis 5102 ns. Die Sync-Pakete von
  Port 0 stehen im Switch (ohne PTP-Funktion) hinter dem Videostrom an; Port 1 sieht kaum Last und damit rund
  10-mal weniger Streuung.
- **PTP mit Patch 2 und Last (ebenda):** Korrektur Mittel 1368 ns (Drift, erwartet 1410) bei Streuung 883 bis 1853 ns;
  `correct_delta` im Mittel 105 ns (−512 … +486); Pfadlaufzeit 5054 bis 5594 ns (ohne Last 5042 bis 5093). Das
  doppelte Nachstellen ist weg (Mittel 1368 statt 706), die größere Streuung kommt von der Warteschlange im Switch
  ohne PTP-Unterstützung (rund +500 ns Laufzeitschwankung bei 2,2 Gbit/s).
- **PTP, was die Korrektur bedeutet:** MTL stellt die Kartenuhr bei jedem Sync um den gemessenen Versatz
  zurück. Die gemeldete Korrektur ist deshalb im Kern die Drift des Oszillators je Sync-Intervall: 11,3 ppm
  (`ptp4l`: −11,3 ppm) × 125 ms = 1,41 µs. Mit einer PTP-Instanz bleibt sie konstant (beobachtet 1374 bis 1433 ns,
  also ±30 ns Messrauschen, wie bei `ptp4l`). Die Güte zeigt die Streuung um diesen Mittelwert, nicht der
  Absolutwert; der Monitor bewertet deshalb die Abweichung vom Median der letzten 8 Syncs.
- **Beide Ports stellen denselben Timer nach (belegt, 2026-11-23, 16:36 bis 16:38):** Die Ports der E830 teilen sich
  einen Quell-Timer (DPDK `ice`: „shared source timer“); MTL startet je Port eine PTP-Instanz, beide stellen nach. Das
  Muster passt genau: Korrektur im Mittel 706 ns (= halbe Drift) mit wechselnden Werten zwischen etwa 0 und 1440 ns;
  ein Modell mit doppelter Korrektur ergibt 701 ns, mit einfacher 1412 ns (beobachtet in den Phasen, in denen nur
  eine Instanz nachstellte: 1408 ns). Folge: Spannweite des Zeitfehlers doppelt so groß, Port 1 sieht keinen
  37-s-Sprung. Behebung: `patches/mtl/v26.09/0002-…`. Nach dem Patch auf Hardware noch zu bestätigen
  (Erwartung: konstante Korrektur um 1,4 µs, `correct_delta` nahe 0).
- **Audio mit Paketzeit unter 0,5 ms** (125, 250, 333 µs): MTL taktet per Ratenbegrenzung, belegt je Sitzung
  zwei Sende-Queues (`ST30_TX_RL_QUEUES_USED`) und sendet je Tonpaket 3 Füllpakete in voller Größe (rund 380 Mbit/s
  bei einem Tonsender mit 125 µs; `DEV(1)` 2556 Mbit/s bei 2178 Mbit/s Video). Ton ab 1 ms taktet per TSC und teilt
  sich eine Queue. Das Anlegen eines dritten Senders dieser Art scheiterte mit `init rl fail -5`, weil nur fünf Queues
  reserviert waren; jetzt `2 × --max-tx-flows + 1`.
- **Sende-Queues am E830-Port (2026-11-23):** Mit 9 angeforderten Sende-Queues scheiterte der Start:
  `ICE_DRIVER: ice_tx_queue_start(): Failed to add lan txq`, `fail to start Tx queue 8`, danach
  `Device failed to Start`, MTL fiel für Port 1 auf TSC-Pacing zurück und `mtl_init` scheiterte (die Queues 0 bis 7
  liefen; Ursache in Firmware oder Scheduler, nicht aufgeklärt). Seit dem Fix für die Tonsitzungen verlangte
  das Programm 2 × `--max-tx-flows` + 1 = 9; jetzt höchstens 7 (`--tx-queues` überschreibt). Mit höchstens 7 Queues
  passen ein Video und drei Töne mit 125 µs, oder ein Video und beliebig viele Töne ab 1 ms (teilen sich eine Queue).
- **`--lcores 2,3`:** MTL übergibt `-l 0,2,3` und DPDK nummeriert die Kerne neu (`--remap-lcore-ids`); „lcore 1“ im
  Log ist damit CPU 2. Ohne die Angabe lief der Scheduler auf CPU 1, die nicht isoliert war.

## Anleitung: Messbilder und Dauerprüfung auf der E830 (ADR 0013, Schritt 6)

Aufbau wie bei der ersten Messung: Testsender auf Port 1, Empfang auf Port 0, PTP über den Switch.

1. **Neu bauen und starten.** Mit MTL (und, falls vorhanden, SVT-JPEG-XS und NDI SDK) bauen, den Testsender mit
   `1920x1080p50` und denselben Flow als Empfang anlegen. Erwartung: Der Tab „Waveform/Vektor“ zeigt das Testbild,
   die Karte „Dauerprüfung“ meldet „eingehalten“.
2. **Ohne Störung des Datenpfads?** Je 5 min mit `--level-check off` und mit `--level-check all` messen, dabei
   Tab „Waveform/Vektor“ und „Vorschau“ offen lassen. Vergleichen: Verluste, beschädigte und verworfene Bilder
   (Pakete, `counters`), Cinst/VRX/FPT-Verteilung im Tab „Video ST 2110-21“. Erwartung: kein Unterschied.
3. **Prüfdichte.** `checkedFps` und Anteil `skippedFrames` (Karte „Dauerprüfung“ bzw. JSON-Bericht) für
   `--level-threads 2`, `4` und `6`; einmal mit einem 1080p50-Flow, einmal mit zwei, wenn möglich mit UHD50
   (Hugepages: je UHD-Flow rund 125 MB für die Rahmenpuffer). Mit `top -H` die Auslastung der Prüfthreads
   (nice 10) und der MTL-Kerne festhalten.
4. **Pegelfehler erkennen.** Einen Sender mit bekannten Grenzverletzungen (Testbild des Monitors mit Störung
   „Pegelfehler“ gibt es bisher nur in der Demo; sonst Referenzgerät oder Datei) senden und prüfen, dass Gamut und
   Y′ nach 2 s als Warnung erscheinen und nach dem Ende als Info.
5. **Abgleich mit einem Referenzgerät** (PRISM, QxL): siehe Prüffrage 6.

Ergebnis als neuer Abschnitt unter „Ergebnisse“ mit der Vorlage oben.

## Offene Prüffragen

Aus dem Quelltext von MTL v26.09 abgeleitet, auf Hardware und gegen EBU LIST zu bestätigen:

1. **IPT in MTL auf 256 ns gerastert.** `rv_tp_on_packet` rechnet `(double)pkt_time - prev_pkt_time`.
   Bei TAI-Zeit um 1,8·10¹⁸ ns hat ein `double` eine Auflösung von 256 ns, die Differenz ist damit auf
   Vielfache von 256 ns gerundet. `ipt_min`/`ipt_max` von MTL sind entsprechend grob; die eigene
   Auswertung (`VideoPacketAnalyzer`) rechnet ganzzahlig. Ähnlich, aber schwächer betroffen: FPT und VRX
   (Sollzeiten in `double`, Fehler bis etwa 0,06 TRS).
2. **Cinst nach MTL-Formel.** MTL berechnet Cinst kumulativ ab dem ersten Paket des Bildes mit
   Abflussfaktor 1,1 (`pkt_idx - (t - t_first)/TRS·1,1`, nach unten auf 0 begrenzt). Bündel spät im Bild
   wirken damit kaum (Demo „Bündel“: Cinst nur am Bildanfang hoch). Ob das dem Modell C aus ST 2110-21
   entspricht oder ein Eimermodell mit Untergrenze je Paket gemeint ist, mit Normtext und EBU LIST klären.
   Die eigene Auswertung folgt bis dahin MTL.
3. **Grenzwerte Ton.** MTL setzt DPVR narrow auf 3 und wide auf 19 Paketzeiten, TSDF narrow auf 1 und
   wide auf 17 Paketzeiten. Mit ST 2110-30/AES67 und Herstellergeräten vergleichen.
4. **FPT und Netzlaufzeit.** MTL prüft `fpt > tr_offset` ohne Abzug der Netzlaufzeit; ein Pfad mit mehr
   Laufzeit (ST 2022-7) kann daran scheitern, obwohl der Sender korrekt ist.
5. **PTP-Zustand.** „Eingerastet“ heißt hier: die letzten 8 Korrekturen unter 1 µs. Schwelle an die
   gemessene Streuung anpassen.
6. **Pegelprüfung nach EBU R 103 (ADR 0013).** Grenzen nach R 103 v3.0 (2020): Y′, R′, G′ und B′ je 10 Bit 20 … 984
   (≈ −5 … 105 %); die frühere Y′-Grenze −1 … 103 % aus v1.1 gilt nicht mehr. Urteil ab mehr als 1 % der Bildfläche
   für 2 s, ohne Tiefpass (R 103 v1.1 nennt einen, die Geräte setzen ihn unterschiedlich um). Mit einem Referenzgerät
   (PRISM, QxL) an denselben Bildern vergleichen: Flächenanteil, Kantenfehler bei 4:2:2, Wirkung eines Filters. Die
   Dauerprüfung läuft auf dem Messrechner mit nice 10; erreichte Rate (`checkedFps`, `skippedFrames`) bei mehreren
   1080p- und UHD-Flows festhalten.
