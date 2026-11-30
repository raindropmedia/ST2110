# ADR 0011: NMOS IS-04 und IS-05 ohne Registry

Status: angenommen

## Kontext

Im Studio gibt es keine NMOS-Registry. Steuerungen (NMOS-Controller, Broadcast-Controller) sollen den Messplatz
trotzdem finden, seine Testsender als Sender sehen und Flows zum Überwachen aufschalten können (AMWA IS-04, IS-05).
IS-04 sieht dafür den Peer-to-Peer-Betrieb vor: Der Knoten kündigt seine Node API per DNS-SD an, Controller
fragen sie direkt ab. Eine Registrierung bei einer Registry entfällt.

## Entscheidung

- **Eigene schlanke Umsetzung** statt nmos-cpp (große Abhängigkeit, eigener Build mit Boost): `NmosApi` (ohne
  Sockets, testbar) liefert Antworten für Pfad und Methode, `NmosServer` bindet sie an cpp-httplib (eigener Port,
  Vorgabe-Beispiel 8091), `MdnsResponder` kündigt `_nmos-node._tcp` an (`api_proto=http`, `api_ver=v1.3`,
  `api_auth=false`; Aufbau und Auswertung der DNS-Nachrichten in `DnsSd`, ohne Sockets testbar). Der Responder
  nutzt `SO_REUSEPORT` und läuft damit neben einem avahi-daemon.
- **IS-04 Node API v1.3** (nur lesend): `self`, `devices`, `sources`, `flows`, `senders`, `receivers`.
  - Sender sind die **Testsender**; zu jedem gehören Quelle und Flow (Format, Auflösung, Rate, Komponenten,
    `video/raw`, `audio/L24`, `video/smpte291`, `video/jxsv`, `video/SMPTE2022-6`). `subscription.active` zeigt, ob gesendet wird.
  - Empfänger sind **Messplätze**: je Flow-Art (Video, Ton, Daten, JPEG XS, ST 2022-6) zwei feste Empfänger.
  - UUIDs sind stabil (FNV-1a im Aufbau von Version 5, aus Maschinenkennung und Name), Versionen ändern sich nur,
    wenn sich der Inhalt der Ressource ändert. Kein Heartbeat, keine Registrierung.
- **IS-05 Connection API v1.1** (`single`): `constraints`, `staged` (GET, PATCH), `active`, `transporttype`,
  `transportfile` (Sender, SDP des Testsenders). Aktivierung nur sofort (`activate_immediate`); geplante
  Aktivierung und die Bulk-API antworten mit 501.
  - **Sender:** `master_enable` und `rtp_enabled` starten und stoppen den Testsender; `destination_ip` und
    `destination_port` ändern das Ziel (der Sender wird dafür gestoppt, geändert und wieder gestartet).
  - **Empfänger:** Aktivieren legt einen überwachten Flow an, und zwar aus `transport_file` (SDP, die Art muss zum
    Empfänger passen) oder aus `multicast_ip`, `source_ip` und `destination_port` mit den Standardwerten der Art.
    Deaktivieren und erneutes Aktivieren entfernen bzw. ersetzen den Flow. Wird der Flow in der Oberfläche
    entfernt, meldet sich der Empfänger als inaktiv.
- **Ein Gleis** je Sender und Empfänger (kein ST 2022-7 über NMOS): die Karte hat keine Kernel-Schnittstellen
  mit passenden Namen und MACs für `interface_bindings`; angegeben wird die Schnittstelle der Standardroute.
- **Registrierung (optional):** `--nmos-registry http://host:port` aktiviert den registrierten Betrieb
  (IS-04 Registration API v1.3, nur http): `NmosRegistrar` (ohne Sockets, mit austauschbarem HTTP-Zugriff
  getestet) legt Knoten, Geräte, Quellen, Flows, Sender und Empfänger in dieser Reihenfolge per POST an, sendet
  geänderte Ressourcen erneut (neue `version`), löscht verschwundene per DELETE und sendet alle 5 s einen Heartbeat. Antwortet
  die Registry mit 404 oder ist sie nicht erreichbar, beginnt der Ablauf mit dem Knoten von vorn; beim Beenden
  meldet sich der Knoten ab. Solange der Knoten registriert ist, ruht die mDNS-Ankündigung; ohne Registrierung
  (Registry weg, vor dem ersten Erfolg) kündigt er sich an wie im Peer-to-Peer-Betrieb. Mit `--nmos-registry auto` sucht der
  Knoten die Registry per mDNS (`MdnsBrowser`: Frage nach `_nmos-register._tcp.local`, Nachfragen nach SRV, TXT
  und A; Antworten kommen unicast an den Absenderport, RFC 6762 6.7). `RegistryDirectory` (ohne Sockets
  getestet) wertet die Antworten aus und wählt eine Registry mit `api_proto=http` und `api_ver` v1.3, kleinste
  `pri`, bei Gleichstand nach Instanzname. Ohne Fund wiederholt der Knoten die Suche (alle 5 s, Suche je 4 s);
  nach fünf Fehlschlägen bei der Registrierung sucht er neu (Registry weg oder gewechselt). Der Responder des
  Knotens antwortet auf Anfragen von Absendern außerhalb von Port 5353 ebenfalls unicast.
- **Aufruf:** `--nmos <adresse:port>` (Vorgabe: aus), `--nmos-address` (Adresse in den Verweisen und im mDNS-Eintrag,
  sonst Schnittstelle der Standardroute), `--nmos-label`. Ohne Anmeldung (kein IS-10): Warnung beim Start,
  nur im Messnetz betreiben.

## Folgen

- Der Zustand der Verbindungen liegt im Speicher; nach einem Neustart sind alle Empfänger inaktiv, Sender
  behalten nur, was `TestSender` beim Start anlegt.
- Die Zeitbezugsangaben (`clocks`) sind Platzhalter (`gmid` 0, `locked` false): MTL liefert keine Grandmaster-Kennung.
- Noch nicht gegen einen echten Controller geprüft (z. B. AMWA NMOS Testing Tool, nmos-js, Sony/EVS-Controller).
  Offen: https/IS-10, laufende Beobachtung der Registry-Liste (die Suche läuft nur ohne Registrierung), Query-WebSocket-Abos des Controllers sind Sache der Registry, IS-05 `bulk`, geplante Aktivierung,
  ST 2022-7 (zwei Gleise), IS-08/IS-09/IS-10, IS-11.
