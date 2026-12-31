# Webhook push API (partner sessie-push)

De SmartEVSE-3 kan afgeronde laadsessies automatisch pushen naar een partner API.
De feature staat standaard **uit** (`webhook_enabled`, default 0) en wordt via de
webinterface geconfigureerd. Dit document beschrijft de flow, de instellingen en
het gedrag bij fouten.

## Waarom deze feature

Handmatig uitlezen of polingen zijn niet nodig: de EVSE weet zelf wanneer een
laadsessie compleet is (plug eruit). Omdat het patroon van OCPP in de firmware
al bestaat (transacties met meterStart/meterStop, gestart/gestopt rond de
connect-status van de pilot), volgt de webhook-implementatie datzelfde patroon:

- Sessiegrens: plug-to-plug. De sessie start bij het insteken (pilot wordt
  actief) en eindigt bij het uithalen (pilot = 12 V / niet verbonden).
  Tussenliggende pauzes (zonnepauzes, vertraagde start, B1/PAUSE) splitten de
  sessie niet.
- meterStart/meterStop: `EVMeter.Import_active_energy` in Wh, precies zoals de
  firmware dat ook voor OCPP-transacties gebruikt.
- Tijden: epoch-seconden, alleen gesynchroniseerd via NTP (`LocalTimeSet`),
  in de payload als ISO 8601 UTC.

## Authenticatie: bearer token

Authenticatie is een statische bearer token:

```
POST {webhook_url}
Authorization: Bearer <webhook_token>
Content-Type: application/json
Idempotency-Key: <session_id>
X-Request-ID: <session_id>
```

De token wordt dus als header meegestuurd, en is adem�beschikbaar als
`{{token}}` in de payload-template, zodat de partner API hem ook als
identificatieveld (ID) kan gebruiken. Er is geen OAuth-flow: bij 401/403 wordt
de sessie met backoff opnieuw geprobeerd (het token is statische config).

## Transport: HTTPS only (Amazon Root CA 1)

Het contract vereist **HTTPS** (AWS ACM-certificaat). Daarom:

- `webhook_url` accepteert alleen `https://`-URL's (`webhook_url_valid()` in de
  core; `http://` wordt geweigerd in de settings-API en web UI).
- Standaard verifieert elke verbinding het servercertificaat tegen de gepinde
  **Amazon Root CA 1** (`WEBHOOK_ROOT_CA` in `webhook.cpp`,
  `WiFiClientSecure::setCACert`). Er is dus geen "insecure" fallback.
- Voor andere partijen (niet-AWS) kan een **custom root CA (PEM)** worden
  ingesteld via `webhook_ca` (max 3800 chars, NVS-opslag). Leeg = de embedded
  Amazon Root CA 1; de tekst `default` wist de custom CA. De settings-API
  retourneert alleen `ca_set` (true/false), nooit het cert zelf.
- V��de eerste verzending wacht de zend-taak op een geldige **NTP-tijdsync**
  (`LocalTimeSet`), zodat `session_start`/`session_end` als ISO-8601 UTC
  (bijv. `2026-05-01T08:00:00Z`) kloppen. Dit geldt ook voor sessies die na een
  reboot uit de queue worden hersteld.

## Payload: configureerbaar JSON-template

De body van de POST wordt gerenderd uit een **template** (`webhook_template`),
zodat veldnamen en structuur per partner aanpasbaar zijn. De webinterface vult
het veld voor met het standaard batch-push schema:

```json
{"idempotency_key":"{{session_id}}","request_id":"{{session_id}}","sessions":[{"partner_customer_ref":"{{customer_ref}}","external_charger_id":"{{charger_id}}","external_session_id":"{{session_id}}","session_start":"{{session_start}}","session_end":"{{session_end}}","kwh":{{kwh}},"meter_start_wh":{{meter_start_wh}},"meter_end_wh":{{meter_end_wh}}}]}
```

Beschikbare placeholders:

| Placeholder | Inhoud |
| --- | --- |
| `{{session_id}}` | stabiel sessie-id (`SE-<serial>-<start>-<counter>`), ook als Idempotency-Key/X-Request-ID |
| `{{token}}` | de bearer token (auth + ID) |
| `{{customer_ref}}` | `webhook_customer_ref` |
| `{{charger_id}}` | `webhook_charger_id` (leeg = `SE-<EVSE-serienummer>`) |
| `{{session_start}}` / `{{session_end}}` | ISO 8601 UTC, bijv. `2026-05-01T08:00:00Z` |
| `{{kwh}}` | energie van de sessie in kWh, 3 decimalen (bijv. `18.420`) |
| `{{meter_start_wh}}` / `{{meter_end_wh}}` | **verplicht** (MID-meterketen-controle): cumulatieve `EVMeter.Import_active_energy` in Wh bij in-/uitpluggen |

Onbekende placeholders (typo's) worden letterlijk overgenomen. Let op: `{{kwh}}`
en de meter-velden zijn getallen en horen in de template zonder aanhalingstekens
te staan; tekstvelden juist m aanhalingstekens. Een leeg template-veld gebruikt
het standaard schema.

- `session_id` is stabiel over alle retry-pogingen heen; de ontvangende API kan
  duplicaten dedupliceren (idempotency_key = request_id = session_id).
- Sessies met 0 kWh (meterStop <= meterStart) worden niet gepusht, maar wel gelogd (\`Webhook: session ended with 0 kWh ...\`): een sessie wordt nooit stil gedropt.

## Test-push (communicatiecheck zonder echte sessie)

Via de webinterface ("Test push") stuurt de EVSE eenmalig een **fictieve sessie** naar het geconfigureerde endpoint: id \`SE-<serial>-TEST-<epoch>\`, 1.000 kWh, start = eind = nu. De push:

- gebruikt het geconfigureerde template, token en TLS-instellingen (dus exact dezelfde code-path als een echte push);
- gaat **niet** via de durable queue en wordt **niet** retried, dus een test verstoort echte sessies niet;
- draait in de webhook-zendtaak, de webserver blokkeert niet;
- het resultaat (HTTP-code) verschijnt als "Last test push" in de status en in de log. 200/201/202/409 = afgeleverd; 401/403/5xx = tijdelijk probleem; overige 4xx = permanent geweigerd.

Trigger via de API: \`POST /settings?webhook_test=1\` (resultaat afterwards uitlezen via \`GET /settings\` -> \`webhook.test_result\`). Handig om endpoint, bearer token, TLS-certificaat en het payload-contract te valideren tegen bv. een mock-endpoint voordat er echte sessies worden gepusht.

**Succes = HTTP 202** (batch geaccepteerd). 200/201/409 worden ook als succes
geclassificeerd: **201 = sessie nieuw aangemaakt, 200 = sessie was al bekend**
(idempotente retry), 409 = sessie bestaat al bij de ontvanger. In alle gevallen
is de session_id identiek, zodat de ontvanger kan dedupliceren.

## Instellingen (web UI / settings API)

| Instelling | Max | Betekenis |
| --- | --- | --- |
| `webhook_enabled` | 0/1 | feature aan/uit, default 0 (uit) |
| `webhook_url` | 192 | volledige endpoint-URL, **alleen `https://`** (TLS vs Amazon Root CA 1), bijv. `https://api.example.com/api/partner/v1/sessions:batchPush` |
| `webhook_token` | 128 | bearer token (header + `{{token}}`); niet uitleesbaar, alleen `token_set`-status |
| `webhook_customer_ref` | 64 | `{{customer_ref}}`: de klant waar deze lader bij hoort |
| `webhook_charger_id` | 64 | `{{charger_id}}`; leeg = `SE-<EVSE-serienummer>` |
| `webhook_template` | 1024 | JSON-template met placeholders; leeg = standaard schema |
| `webhook_ca` | 3800 | optionele custom root CA (PEM) voor TLS; leeg = embedded Amazon Root CA 1, `default` = wissen |

In de webinterface worden de configvelden alleen getoond als de webhook
aanstaat. Een leeg token-veld betekent "unchanged": het bestaande token blijft
staan. De statuspagina toont `token_set` en `ca_set` (true/false) in plaats van
de geheime waarden zelf.

**Meter-verplichting:** de webhook heeft een EV-meter (MID/Modbus,
`EVMeter.Type != 0`) nodig voor `meter_start_wh`/`meter_end_wh`. Zonder meter
wordt `webhook_enabled=1` geweigerd in de settings-API, toont de status
`meter_ok=false` (met waarschuwing in de web UI), en worden sessies niet
getrackt.

## Foutafhandeling en persistentie

- Elke afgeronde sessie wordt direct weggeschreven naar LittleFS
  (`/webhook_queue.txt`, max 10 sessies). Bij een volle queue valt de oudste
  sessie weg. De queue overleeft reboot, WiFi-uitval en stroomuitval.
- De **actieve sessie** (bezig met laden) wordt eveneens weggeschreven (regel
  `WAS2 ...` in hetzelfde bestand) zodra de sessie start en bij elke wijziging.
  Na een stroomuitval mid-sessie herstelt de EVSE de sessie bij het opstarten:
  de sessie loopt gewoon door (of wordt bij het uithalen w�hrend de stroom
  weg was direct afgerond) met de **originele `meter_start_wh`**. Zo blijft de
  MID-meterketen (`meter_start_wh` van de volgende sessie = `meter_end_wh` van
  de vorige) intact, ook na een stroomuitval. Queue-bestanden zonder `WAS2`-regel
  (oudere firmware) laden gewoon zonder actieve sessie.
- HTTP 200/201/202/409: record verwijderd uit de queue.
- 401/403/5xx/timeout/connectiefout: record blijft in de queue, exponentiele
  backoff (30 s, 60 s, 120 s, ... max 1 uur), met dezelfde `session_id`.
- Andere 4xx (400, 404, ...): permanent, record wordt verwijderd.
- `/erasesettings` leegt ook de webhook-queue (alle build-varianten).

De HTTP-verwerking draait in een eigen FreeRTOS-taak, buiten de
tijd-kritische lussen (Timer10ms/Timer1S): de laadregeling merkt er niets van.

## Tests

De portable core (`src/webhook_core.*`) heeft geen Arduino-afhankelijkheden en
is unit-getest in de PlatformIO `native`-omgeving (`test/test_webhook/`, Unity),
inclusief template-rendering (standaard schema, aangepaste veldnamen, onbekende
placeholders, buffer-sizing). De GitHub Actions workflow
`.github/workflows/pio-test.yaml` draait deze tests plus een ESP32
release-build met geheugenbudget-check op elke push.
