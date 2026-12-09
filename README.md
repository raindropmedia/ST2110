# ST2110 – Messplatz für SMPTE ST 2110

`st2110-monitor` empfängt ST-2110-Flows unter Linux mit der
[Intel Media Transport Library (MTL)](https://github.com/OpenVisualCloud/Media-Transport-Library) und
bewertet sie wie ein Broadcast-Messgerät: Video-Timing nach ST 2110-21, Ton nach ST 2110-30, PTP und
ST 2022-7 für **mehrere Flows gleichzeitig**, dazu die **Erkennung aller Flows im Netz** mit Adressen,
Datenraten und geschätztem Format, mit Web-Oberfläche und JSON-Berichten. Einsatz: Studio und Lehre an der Hochschule Düsseldorf
(HSD), Inbetriebnahme von ST-2110-Geräten, Vorarbeit für ST 2110 im
[Studio-Gateway](https://github.com/raindropmedia/studio-gateway).

**Stand:** Kern, Demo und Oberfläche laufen und sind getestet. Der Empfang über MTL kompiliert und linkt
gegen MTL v26.09 mit eigenem Patch, ist aber **noch nicht auf einer Karte gelaufen**. Messwerte gelten erst
nach dem Abgleich mit EBU LIST als belastbar (`docs/MESSUNGEN.md`).

![Flows](docs/bilder/flows.png)

## Funktionen

Angelehnt an die Ansichten von Telestream PRISM und Phabrix QxL, soweit MTL die Daten liefert:

| Ansicht | Inhalt |
| --- | --- |
| Flows | **Überwachte Flows** (Name, Art, Format, Ziel P/R, Quelle, PT, Datenrate P/R, Pakete/s, Verlust, Urteil; anzeigen, entfernen, hinzufügen per Angabe oder SDP), **im Netz erkannte Flows** (Ziel, Quelle, Art, geschätztes Format, PT, SSRC, Datenrate, Pakete/s, Sequenzfehler, DSCP, VLAN; per Klick überwachen), **per SAP angekündigte Sitzungen** |
| Vorschau | **Bild** des gewählten Videoflows als JPEG (Größe 480 / 960 / voll / UHD, 1–50 Bilder/s, Qualität wählbar, Vollbild, gemessene Bild- und Datenrate) bzw. **Ton** zum Anhören (Kanalpaar wählbar, Lautstärke) mit **Pegelmessern** aller Kanäle in dBFS ([ADR 0006](docs/adr/0006-vorschau.md)) |
| Übersicht | für den in der Kopfzeile gewählten Flow: Kacheln je Pfad mit Urteil narrow/wide/failed, Cinst, VRX, FPT, Latenz, RTP-Offset, IPT; Ton DPVR/TSDF; PTP; 2022-7; Verluste; Verläufe |
| Video ST 2110-21 | **Interpacket-Timing-Histogramm** (IPT, Sollwert TRS), Cinst- und VRX-Histogramm mit narrow/wide-Grenzen, Verläufe je Bild (Cinst, VRX, FPT, Latenz, RTP-Offset, IPT max), Kenngrößen und Grenzwerte, Fehlerursachen |
| Paketprofil | Ankunft **jedes Pakets** eines Bildes gegen die Sollzeit TR_OFFSET + (i+1)·TRS, Cinst und VRX über dem Bild, Ankunftsverlauf; letztes oder schlechtestes Bild |
| Ton ST 2110-30 | DPVR- und IPT-Histogramm, DPVR und TSDF je 200 ms mit Grenzen |
| PTP | Zustand (eingerastet/nicht eingerastet/kein Sync), Korrektur der Kartenuhr je Sync als Verlauf und Histogramm, UTC-Versatz |
| ST 2022-7 | Pfadversatz R − P je Bild (Verlauf, Histogramm), Verluste je Pfad, rekonstruierte Bilder |
| Pakete | Pakete, Rate, Datenrate, Verluste, Umordnung, Duplikate, falsche Payload-Typen/SSRC je Pfad |
| Ereignisse | Urteilswechsel, PTP-Zustand, Paketverluste, beschädigte Bilder mit Zeitstempel |

Alle Ansichten außer „Flows“, „PTP“ und „Ereignisse“ zeigen nur den gewählten Flow; was zur Art des
Flows nicht passt (z. B. Paketprofil bei Ton), ist ausgegraut. Auswahl und Ansicht stehen in der Adresse
(`#tab=video&flow=v1`), Links lassen sich also weitergeben.

Weitere Funktionen: SDP-Import (`--sdp`, alle Medien, DUP-Gruppen ergeben P und R), JSON-Lines-Berichte je Intervall
und als Zusammenfassung, Zurücksetzen und Anhalten der Anzeige, **Demo-Betrieb ohne Karte** mit
umschaltbaren Störungen (Jitter, Bündel, zu spät, Verlust, Pfadversatz, Ton-Jitter, PTP unruhig) für die Lehre;
die Demo simuliert auch weitere Flows im Netz, PTP-Pakete, Zusatzdaten und SAP-Ankündigungen.

![Flow-Übersicht](docs/bilder/flow-uebersicht.png)

| Bildvorschau (Demo-Testbild) | Ton: Pegel und Anhören |
| --- | --- |
| ![Bildvorschau](docs/bilder/vorschau-video.png) | ![Tonvorschau](docs/bilder/vorschau-ton.png) |

| Bündel (wide) im Video-Timing | Paketprofil des schlechtesten Bildes |
| --- | --- |
| ![Video](docs/bilder/video-buendel.png) | ![Paketprofil](docs/bilder/paketprofil-buendel.png) |

Waveform und Vektorskop aus den Originalwerten mit Pegelprüfung nach EBU R 103 (Demo, Störung „Pegelfehler“).
Daneben prüft eine **Dauerprüfung** jedes Bild der Video- und NDI-Flows auch ohne geöffnete Oberfläche
(Gamut R′G′B′ und Y′ außerhalb −5 … 105 % auf mehr als 1 % der Bildfläche für 2 s, Sperrwerte ab einem
Bildpunkt); Ergebnis als Chip „Pegel“, Kachel in der Übersicht, Ereignis und im JSON-Bericht
([ADR 0013](docs/adr/0013-waveform-und-vektorskop.md)):

![Waveform und Vektorskop](docs/bilder/waveform-vektor.png)

## Woher die Werte kommen

- **Urteil und Bildwerte:** Timing-Parser von MTL (`st20_rx_tp_meta`, `st30_rx_tp_meta`), also die
  Rechnung, die MTL selbst prüft.
- **Histogramme und Paketprofile:** eigene Auswertung je Paket. Dafür braucht MTL den Patch aus
  `patches/mtl/` (Rückruf `notify_tp_packet` mit PTP-korrigiertem Hardware-Zeitstempel je Paket,
  [ADR 0003](docs/adr/0003-paket-rueckruf-als-mtl-patch.md)). Ohne Patch fehlen nur diese Ansichten.
  Die eigene Auswertung rechnet mit ganzzahligen Zeitabständen; MTL rechnet IPT in `double`, was bei
  heutiger TAI-Zeit auf 256 ns rastert (siehe `docs/MESSUNGEN.md`).
- **PTP:** `ptp_sync_notify` von MTL. Grandmaster-Kennung, Domäne und Pfadverzögerung stellt MTL nicht bereit.
- **Demo:** Ohne MTL-Bilder (Demo) liefert die eigene Auswertung auch Urteil und Bildwerte, mit denselben
  Formeln und Grenzwerten wie MTL (`src/core/VideoTimingModel.cpp`, `AudioPacketAnalyzer.cpp`).

## Bauen

```bash
# Entwicklung (Linux oder macOS, ohne MTL): Kern, Tests, Demo, Oberfläche aus webui/
# Unter macOS fehlt die Flow-Erkennung (--discover, braucht AF_PACKET); Messen nur unter Linux.
cmake --preset dev && cmake --build --preset dev && ctest --preset dev
./build/dev/st2110-monitor --demo          # http://127.0.0.1:8090/

# Messplatz (MTL mit Patch installiert, scripts/install-mtl.sh)
cmake --preset release && cmake --build --preset release && sudo cmake --install build/release
```

## Messen

```bash
sudo st2110-monitor --port 0000:af:00.0 --local-ip 192.168.100.10 \
     --red-port 0000:af:00.1 --red-local-ip 192.168.101.10 \
     --sdp config/local/kamera1.sdp --sdp config/local/pult.sdp \
     --video 239.100.0.11:20000,format=1920x1080i50,name=Kamera 2 \
     --discover eno1 --http 0.0.0.0:8090 --output config/local/messung.jsonl
```

Flows: `--video ip:port[,red=ip:port][,format=1920x1080p50][,pt=96][,source=ip][,red-source=ip][,name=Text]`
und `--audio ip:port[,red=…][,format=L24/48000/2][,ptime=1][,pt=97][,source=…][,name=…]`, beliebig oft;
`--sdp` übernimmt alle Video- und Tonmedien. Weitere Flows zur Laufzeit über die Oberfläche
(höchstens `--max-flows`, Vorgabe 8). 1080i50 ist `format=1920x1080i50` (Halbbilder je Sekunde).
`--help` zeigt alle Optionen.

**Pegelprüfung (EBU R 103):** `--level-check all|off|<bilder/s>` (Vorgabe `all`: jedes Bild, soweit die
Rechenzeit reicht), `--level-threads <n>` (Vorgabe 2, gemeinsam für alle Flows, gerecht verteilt, unter Linux mit
niedrigerer Priorität), `--level-area-pct <%>` (Vorgabe 1) und `--level-min-sec <s>` (Vorgabe 2). Bilder, für die kein
Thread frei war, zählen als ausgelassen (`skippedFrames`); mehr Kerne erhöhen die Prüfdichte.

**Testsender:** Über einen zweiten Port derselben Karte sendet das Programm Testbild (Farbbalken, Grautreppe,
laufendes Quadrat, Blitz zu jeder vollen Sekunde) und Testton (1 kHz links mit EBU-Kennung, 2 kHz rechts, weitere
Kanäle je 500 Hz · Kanalnummer, −18 dBFS). Sender und Empfang laufen in derselben MTL-Instanz und nutzen
dieselbe PTP-Zeit ([ADR 0007](docs/adr/0007-testsender-und-erkennung-am-verwaltungsport.md)). Beide Ports müssen
am selben Netz (Switch mit PTP und IGMP) hängen; ein Kabel direkt zwischen den Ports reicht nicht, weil dann am
Empfangsport kein PTP-Grandmaster ankommt.

`--tx-pacing tsn` schaltet das Pacing von der Ratenbegrenzung auf die Launch-Time der Karte (braucht PF, PTP und
Unterstützung durch Karte und Treiber); je Videosender stellt „Start-VRX“ den Vorlauf in Paketzeiten ein (`start-vrx=`).

Nur der Sendeport wird beim Start angegeben (`--tx-port`, `--tx-local-ip`; `--max-tx-flows` und `--tx-queues`
reservieren Sende-Queues: ein Videosender braucht eine, Ton mit Paketzeit unter 1 ms zwei, höchstens 7 automatisch). Alles Weitere stellt man im Tab **Testsender** der Oberfläche ein: Video (Auflösung, Bildrate,
Zeilensprung), Ton (Abtastrate 48/96 kHz, 16/24 Bit, 1–64 Kanäle, Paketzeit 125 µs bis 4 ms), Ziel und
Payload-Typ; Anlegen, Starten, Stoppen, Ändern, Löschen. Der Start wartet bei MTL bis zu 3 min auf PTP und läuft
im Hintergrund. Über „Überwachen“ lässt sich der gesendete Strom gleich am Empfangsport messen. Wer will, gibt
Sender schon beim Start vor:

```bash
sudo st2110-monitor --port 0000:01:00.0 --local-ip 192.168.211.100 \
     --tx-port 0000:01:00.1 --tx-local-ip 192.168.211.101 \
     --tx-video 239.211.0.1:20000,format=1920x1080p50 --tx-audio 239.211.0.2:30000,format=L24/48000/2 \
     --video 239.211.0.1:20000,format=1920x1080p50,name=Testbild \
     --audio 239.211.0.2:30000,format=L24/48000/2,name=Testton --http 0.0.0.0:8090
```

## Als Dienst betreiben (systemd)

Nach dem Bauen (`cmake --preset release && cmake --build --preset release`):

```bash
sudo scripts/install-service.sh            # Programm nach /usr/local/bin, Skripte und Oberfläche nach /opt/st2110, Units
sudoedit /etc/default/st2110               # PCI-Adressen, IPs, Optionen (ST2110_ARGS)
sudo systemctl enable --now st2110-host st2110-monitor
journalctl -u st2110-monitor -f
```

`st2110-host.service` legt die Hugepages an und bindet die Ports aus `ST2110_BIND_PORTS` an `vfio-pci` (beim
Beenden gibt es sie zurück); `st2110-monitor.service` hängt daran, startet bei Fehlern neu und beendet MTL
sauber (SIGINT). `scripts/install-service.sh --remove` entfernt den Dienst, `/etc/default/st2110` bleibt.
Die Web-Oberfläche hat keine Anmeldung: `--http` an die Verwaltungsadresse binden, nicht an `0.0.0.0`; der
Verwaltungsport darf nie in `ST2110_BIND_PORTS` stehen.

**Pixelformate nach ST 2110-20:** Video-Flows tragen jetzt Abtastung und Bittiefe: YCbCr 4:2:2, 4:2:0, 4:4:4 und RGB mit 8, 10, 12
oder 16 Bit (die 16 Formate, die MTL als `st20_fmt` kennt) sowie den Packmodus BPM, GPM oder GPM_SL. In `--video` und in der Oberfläche
als `sampling=YCbCr-4:2:2|YCbCr-4:2:0|YCbCr-4:4:4|RGB`, `depth=8|10|12|16` und `packing=BPM|GPM|GPM_SL`; aus einer SDP kommen sie aus
`sampling`, `depth` und `PM`. Nicht dabei sind 16-Bit-Gleitkomma (16f), XYZ, CLYCbCr, ICtCp, Key und Tiefe 14 (MTL kennt sie nicht).
**Erkennung** im Netz: Aus den Segmenten aufeinanderfolgender Pakete einer Zeile (Länge, Versatz) ergibt sich die Pixelgruppe und daraus
Abtastung und Tiefe, aus dem Ende der letzten Zeile die Breite, aus der Zeilenzahl die Höhe. Formate mit gleicher Pixelgruppe sind auf der
Leitung nicht zu trennen (YCbCr 4:4:4 und RGB gleicher Tiefe; 3 Byte je Bildpunkt trifft auf RGB 8, 4:4:4 8, 4:2:2 12 und 4:2:0 16 Bit zu):
die Oberfläche zeigt das wahrscheinlichste Format und nennt die übrigen. Der Packmodus ist nur dann sicher (GPM), wenn ein Paket mehrere
Zeilensegmente trägt, sonst „BPM (oder GPM)“. Die Vorschau rechnet nur YCbCr 4:2:2 mit 10 Bit um.
**Testsender** (`--tx-video …,sampling=…,depth=…,packing=…` und Tab „Testsender“): alle 16 Formate und alle Bildraten; das Testbild
erzeugt der Messplatz selbst als Pixelgruppen (für 4:2:2 10 Bit bitgleich zum bisherigen Testbild). 4:2:2 10 Bit mit BPM läuft wie
bisher über `st20p_tx`, alle anderen Formate und GPM über `st20_tx` (Frame-Ebene); 4:2:0 nur progressiv. Noch nicht auf Hardware
geprüft (ADR 0009).

**Kolorimetrie:** Video- und JPEG-XS-Flows übernehmen `colorimetry`, `TCS` und `RANGE` aus der SDP; in `--video`/`--jxs` und in der
Oberfläche als `colorimetry=BT601|BT709|BT2020|BT2100|…`, `tcs=SDR|PQ|HLG|…` und `range=NARROW|FULLPROTECT|FULL`. Fehlen `TCS` oder
`RANGE`, gelten nach ST 2110-20 SDR und NARROW; fehlt `colorimetry`, nimmt der Messplatz BT709 an und zeigt das als Annahme
(Snapshot `video.color` bzw. `jxs.color`). Unbekannte Werte in einer SDP gelten als nicht angegeben. Der Testsender sendet BT709 SDR
(YCbCr NARROW, RGB FULL) und lehnt andere Angaben ab. Grundlage für Waveform und Vektorskop (ADR 0013, Schritt 1).

**NMOS (IS-04/IS-05, ohne Registry):** `--nmos 0.0.0.0:8091` startet eine Node API (v1.3) und eine Connection API (v1.1) und kündigt den Knoten per mDNS
(`_nmos-node._tcp`) an; `--nmos-address` und `--nmos-label` passen Adresse und Namen an. Die Testsender erscheinen als Sender (Starten, Stoppen, Ziel ändern per
`staged`/`active`, SDP unter `transportfile`), dazu gibt es je Flow-Art zwei Empfänger („Messplätze“): Aktivieren mit SDP oder Adresse legt einen überwachten Flow an,
Deaktivieren entfernt ihn. Mit `--nmos-registry http://host:port` (oder `auto`: Suche per mDNS `_nmos-register._tcp`, kleinste Priorität, api_ver v1.3) registriert sich der Knoten zusätzlich bei einer Registry (IS-04 Registration API v1.3: Ressourcen, Heartbeat alle 5 s, Neuanmeldung, Abmeldung beim Beenden; mDNS ruht solange). Nur sofortige Aktivierung, ein Gleis, ohne Anmeldung (nur im Messnetz); ungeprüft gegen einen echten Controller ([ADR 0011](docs/adr/0011-nmos-is04-is05-ohne-registry.md)).
Beispiel: `curl localhost:8091/x-nmos/node/v1.3/senders`, `curl -X PATCH localhost:8091/x-nmos/connection/v1.1/single/senders/<id>/staged -d '{"master_enable":true,"activation":{"mode":"activate_immediate"}}'`.

**JPEG XS (ST 2110-22):** `--jxs <ip:port[,format=1920x1080p50,pt=112,…]>` oder per `--sdp` (`jxsv`), in der Oberfläche und über die Erkennung
(Bildanfänge mit SOC-Marker hinter dem 4-Byte-Kopf nach RFC 9134). Tab „JPEG XS ST 2110-22“: Paketierung (K), Übertragungsmodus (T), Halbbild (I),
F-, SEP- und P-Zähler, Verluste, Pakete und Bytes je Bild (konstante oder schwankende Datenrate, Bits je Pixel), Datenrate, Zeitstempelschritt, erstes
Paket gegen die PTP-Sollzeit, Sendedauer je Bild und Paketabstände; aus dem Codestream-Kopf (SOC, CAP, PIH, CDT) Profil, Level, Sublevel, Größe,
Komponenten, Abtastung, Bittiefe, Zerlegung, verlustfrei. MTL hat für ST 2110-22 keinen Timing-Parser und liefert keine Paketzeiten; deshalb gibt
es den **MTL-Patch 0004** (`notify_rtp_packet` an `st22_rx_ops`: RTP-Paket mit Ankunftszeit, `ST22_RX_PACKET_HOOK`). Das Urteil heißt „in Ordnung /
Warnung / Fehler“ und beruht auf beobachteten Fehlern; ein narrow/wide-Urteil nach ST 2110-21 gibt es hier nicht. MTL empfängt nur die
Codestream-Paketierung (K=0); Pakete der Slice-Paketierung werden gemessen, aber nicht zu Bildern zusammengesetzt. Ungeprüft auf Hardware (ADR 0010).
**NDI (SDK 6, Verwaltungsnetz):** `--ndi "RECHNER (Kamera 1)"` überwacht eine NDI-Quelle, `--tx-ndi "Name[,format=…,channels=2,timecode=wall]"` sendet Testbild
und Testton als NDI-Quelle; in der Oberfläche: Karte „NDI-Quellen im Netz“ (Überwachen mit einem Klick), Tab „NDI“ (Bildrate, Bildabstand, Zeitcode, Versatz/Jitter/Drift
gegen den Sendezeitstempel, verworfene Bilder und Tonblöcke, Warteschlange, Verbindungen, Schnittstellenrate), Vorschau mit Ton. Die Messung liefert Werte der Anwendungsebene
(das SDK gibt keine Pakete heraus), das Urteil beruht auf beobachteten Fehlern. Voraussetzung: das NDI SDK 6 von ndi.video (eigene Lizenz, nicht im Repository):
Installer ausführen, dann `scripts/install-ndi-sdk.sh "<Pfad>/NDI SDK for Linux"` und neu bauen (`NDI SDK gefunden` in der cmake-Ausgabe); ohne SDK läuft alles andere unverändert.
`--ndi-extra-ips a,b` fragt zusätzliche Adressen ab (andere Subnetze), `--no-ndi` schaltet NDI aus. **Ungeprüft gegen die echte Bibliothek** ([ADR 0012](docs/adr/0012-ndi.md)).

**Vorschau für JPEG XS:** Der Tab „Vorschau“ zeigt auch JPEG-XS-Flows (Codestream wird mit dem Decoder von SVT-JPEG-XS dekodiert, bei kleiner Vorschau gleich in halber oder viertel Auflösung); ohne SVT-JPEG-XS im Programm erscheint ein Hinweis.
**Testsender für JPEG XS:** `--tx-jxs <ip:port[,format=…,depth=8|10|12,bpp=3,pt=112]>` (Kompression als `bpp=3`, `bpp=5/2` oder Verhältnis `bpp=1:8`, bezogen auf unkomprimiertes 4:2:2) bzw. Art „Testbild JPEG XS“ in der Oberfläche kodiert das
Testbild mit [SVT-JPEG-XS](https://github.com/OpenVisualCloud/SVT-JPEG-XS) (4:2:2, konstante Bitrate, Codestream-Paketierung) und sendet es über
`st22_tx`; mit SDP-Export (`jxsv`). Der Encoder ist optional: `scripts/install-svt-jpegxs.sh`, danach cmake neu konfigurieren.

**Weitere Flow-Arten:** `--anc <ip:port[,…]>` überwacht Zusatzdaten nach ST 2110-40 (Tab „Zusatzdaten ST 2110-40“: Zählung je
DID/SDID mit Namen, Zeilen, RTP-Zeitstempelschritt, Zeitbezug zur PTP-Zeit, Verluste, letztes Bild; über `st40_rx` von
MTL), `--hbrmt <ip:port[,…]>` SDI über IP nach ST 2022-6 (Tab „SDI ST 2022-6“: Nutzdaten-Header nach Abschnitt 6.4 mit
Klartext, Sequenznummern, Datagramme je Bild gegen Abschnitt 6.5, FRCount, Zeitstempelschritt, Datenrate; MTL kennt
ST 2022-6 nicht, die Pakete kommen im RTP-Passthrough). Beide auch per `--sdp` (`smpte291`, `SMPTE2022-6`), Oberfläche
und Erkennung. Das Urteil heißt hier „in Ordnung / Warnung / Fehler“, weil beide kein narrow/wide kennen (ADR 0008).
Die Demo enthält je einen Flow davon. Empfang noch nicht auf Hardware geprüft.

**Tab „Zeitbezug ST 2110-10“:** Systemprüfung für jeden Flow aus vorhandenen Messwerten: PTP, RTP-Zeitstempel gegen PTP-Zeit
(Latenz, bei Ton DPVR), Zeitstempelschritt und RTP-Offset (Grenzen von MTL), Paketverlust, vertauschte und doppelte
Pakete, falscher Payload-Typ oder SSRC, Payload-Typ im dynamischen Bereich, Hardware-Zeitstempel. Ein eigenes
ST-2110-10-Gerüst gibt es in MTL nicht; ST 2110-10 nennt keine Grenzwerte für den Verkehr.

**Tab „System“:** zeigt den Messrechner (Kernel, CPU, Hugepages, IOMMU, Kernel-Parameter) und alle Intel-Netzwerkkarten
mit PCI-Adresse, Treiber und Firmware, PCIe-Anbindung (Warnung bei weniger Lanes als möglich), Link, MAC sowie dem
**SFP-Modul** (Hersteller, Teilenummer, Seriennummer, Datum, Wellenlänge, Leitungslänge, Temperatur, Sende- und
Empfangsleistung, Laserstrom, Alarme und Schwellen; über `ethtool -m`, dazu `apt install ethtool`). Der Tab ist nur
eine Anzeige und braucht keine Anmeldung. Ein Port an `vfio-pci` hat keine Kernel-Schnittstelle mehr: Seine Angaben
stammen aus der Momentaufnahme, die `scripts/setup-host.sh bind` vor dem Binden unter `/run/st2110/nic/<pci>.txt`
ablegt (auch einzeln mit `setup-host.sh snapshot <pci>`); Diagnosewerte sind dann nicht live. Wer die Live-Werte
braucht, gibt den Port kurz mit `setup-host.sh unbind` zurück.

**SDP des Testsenders:** Im Tab „Testsender“ zeigt die Schaltfläche „SDP“ die Beschreibung des Senders (Kopieren, Herunterladen); per
API `GET /api/tx/<id>/sdp`. Sie enthält Pixelformat, Packmodus, Rate und Zeilensprung, Kanäle und Paketzeit bei Ton, die ANC-Datenarten bzw.
ST 2022-6 sowie `ts-refclk` als „traceable“ (MTL liefert keine Grandmaster-Kennung).

**Testsender für ANC und ST 2022-6:** `--tx-anc <ip:port[,format=1920x1080p25,pt=100]>` sendet in jedem Bild vier ANC-Pakete
(Payload-ID, Zeitcode ATC, AFD, CEA-708) über `st40_tx`; die Nutzdatenwörter sind Platzhalter, DID, SDID, Zeilen und Zeitbezug
stimmen. `--tx-hbrmt <ip:port[,pt=98]>` sendet SD-SDI (625 Zeilen, 25 Hz, 4:2:2 10 Bit, 982 Datagramme je Bild zu 1376 Byte,
Platzhalter-Nutzlast) im RTP-Passthrough über `st20_tx`. MTL erkennt Bilder am wechselnden RTP-Zeitstempel: Alle Datagramme eines
Bildes tragen deshalb denselben 27-MHz-Zeitstempel (die Norm sieht einen je Datagramm vor), und CF = 0 (kein Video-Zeitstempel).
Beides auch im Tab „Testsender“. Noch nicht auf Hardware geprüft; ob MTL den ST-2022-6-Strom im RTP-Passthrough wie gewünscht
taktet, zeigt erst der Empfang mit dem eigenen Tab „SDI ST 2022-6“.

**Erkennung:** Im DPDK-Betrieb liest das Programm von selbst auf dem **Verwaltungsport** (Schnittstelle mit der
Standardroute) alle UDP/RTP-Flows mit und empfängt SAP; `--no-discover` schaltet das ab. Mit IGMP-Snooping im
Switch sieht der Verwaltungsport nur SAP und selbst abonnierte Gruppen, für eine vollständige Sicht braucht es
einen Spiegelport. `--discover <schnittstelle>` wählt eine andere **Kernel**-Schnittstelle. Die Karte im DPDK-Betrieb sieht nur abonnierte Flows; für die Erkennung deshalb eine
eigene Schnittstelle an einem Spiegelport (oder ohne IGMP-Snooping) vorsehen
([ADR 0005](docs/adr/0005-mehrere-flows-und-erkennung.md)). Braucht CAP_NET_RAW. Ohne `--port` läuft das
Programm als **reiner Netz-Scanner**, auch ohne MTL: `sudo st2110-monitor --discover eno1`.

**Aussagekraft:** Nur mit Hardware-Zeitstempeln und PTP (beides Vorgabe) sind die Werte belastbar.
`--no-hw-timestamp`, `--no-ptp` und `kernel:`-Ports dienen nur als Funktionstest; die Oberfläche warnt dann.

**Web-Oberfläche:** ohne Anmeldung. Vorgabe ist `127.0.0.1:8090`; im Messnetz nur bewusst mit
`--http 0.0.0.0:8090` freigeben ([ADR 0004](docs/adr/0004-web-oberflaeche-im-programm.md)).

### JSON Lines

| `type` | Inhalt |
| --- | --- |
| `start` | Formate, Adressen, Hardware-Zeitstempel und PTP an/aus |
| `interval` | je Intervall und Flow (`flows.<id>`): je Pfad Urteil, Zähler, Min/Mittel/Max, Histogramm-Kurzform p50/p99/max, Pfadversatz, Zähleränderungen, Pegelprüfung (`levelCheck`: geprüfte/ausgelassene Bilder, Bilder mit Verletzung, größte Fläche); dazu PTP |
| `summary` | dasselbe über die ganze Messung |

`--output -` schaltet die Berichte ab. Rückgabewerte: 0 = empfangen, 1 = Optionen fehlerhaft,
2 = Start fehlgeschlagen, 3 = nichts empfangen.

### API

| Aufruf | Zweck |
| --- | --- |
| `GET /api/info` | Programmstand, Paket-Rückruf vorhanden, Demo |
| `GET /api/flows` | überwachte, erkannte und per SAP angekündigte Flows, Status der Erkennung |
| `POST /api/flows` | Flow überwachen: `{"kind":"video","spec":"239.1.1.1:20000,format=1920x1080p50"}`, `{"sdp":"v=0…"}` oder `{"sap":"<schlüssel>"}` |
| `DELETE /api/flows/<id>` | Flow nicht mehr überwachen |
| `GET /api/preview/video?flow=v1&width=960&fps=25&quality=80&after=n` | Vorschaubild als JPEG; wartet bis 250 ms auf ein Bild neuer als n (Größe in `X-Preview-Width`/`-Height`, 204 bis zum ersten Bild) |
| `GET /api/scope?flow=v1&views=luma,vector&line=-1&gain=1&fps=5&after=n` | Waveform und Vektorskop als Intensitätsbilder (8 Bit, hintereinander); Lage, Farbangaben und Pegelprüfung (EBU R 103) in `X-Scope-Info` (JSON); 204 bis zur ersten Auswertung, 409, wenn die Quelle keine Messbilder liefert (ADR 0013) |
| `GET /api/preview/audio?flow=a1&from=n&pair=0` | Ton ab Abtastwert n, Kanalpaar als 16 Bit stereo, Pegel aller Kanäle in `X-Audio-Peaks` |
| `GET /api/snapshot?flow=v1&window=60` | Werte, Histogramme, Verläufe und Profile eines Flows, PTP, Ereignisse, Flow-Liste |
| `GET /api/tx` | Testsender: Sendeport, Höchstzahl, Einträge mit Zustand (`stopped`, `starting`, `sending`, `stopping`, `error`); `{"available": false}` ohne `--tx-port` |
| `POST /api/tx` | Testsender anlegen: `{"kind":"audio","spec":"239.211.1.1:30000,format=L24/48000/8,ptime=125us","start":true}` (spec wie `--tx-video`/`--tx-audio`) |
| `PUT /api/tx/<id>` | Einstellungen ändern (`{"spec":"…"}`), nur im Zustand `stopped` oder `error` |
| `POST /api/tx/<id>/start`, `POST /api/tx/<id>/stop` | Senden starten (im Hintergrund, MTL wartet auf PTP) bzw. beenden |
| `GET /api/tx/<id>/sdp` | SDP-Beschreibung des Testsenders (`application/sdp`; Quellfilter = Adresse des Sendeports) |
| `DELETE /api/tx/<id>` | Testsender löschen |
| `GET /api/system` | Host (Kernel, CPU, Hugepages, IOMMU) und Netzwerkkarten: PCI, Treiber, Link, ethtool-Angaben, SFP-Modul (Hersteller, Teilenummer, Seriennummer, Diagnosewerte, Alarme); nur lesend, 5 s zwischengespeichert |
| `POST /api/reset` | Messwerte zurücksetzen |
| `GET/POST /api/demo` | Störung der Demo abfragen bzw. setzen (`{"preset": "burst"}`) |

## Hardware

Referenz ist die **Intel E830-XXVDA2** (geliefert mit E830-L-Controller, `8086:12de`), siehe
[ADR 0002](docs/adr/0002-netzwerkkarte-e830.md) und [Inbetriebnahme](docs/hardware/e830-xxvda2.md).
`scripts/check-e830.sh` prüft den Rechner, `scripts/setup-host.sh` richtet Hugepages und Ports ein.

## Dokumentation

- [Architekturentscheidungen](docs/adr/README.md)
- [Inbetriebnahme E830-XXVDA2](docs/hardware/e830-xxvda2.md)
- [Messungen und offene Prüffragen](docs/MESSUNGEN.md)

## Lizenz

Noch festzulegen. MTL steht unter BSD-3-Clause; der Patch in `patches/mtl/` ändert MTL-Quelltext und
folgt dessen Lizenz.
