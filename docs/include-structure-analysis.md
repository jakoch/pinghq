# Include-Struktur und `cpplint`-Regel `build/include_what_you_use` — Analyse

**Datum (Baseline):** 2026-11-30
**Repo-Stand (Baseline):** `e836f36` (`main`)
**Datum der Nachmessung:** 2026-11-30 (Branch `feature/include-cleanup`, Messungen bei `b3fbbe7` durchgeführt)
**Art:** Ursprünglich Nur Analyse; Abschnitt 9 dokumentiert die Messungen **nach** der Optimierung. Alle Rohdaten wurden im Session-Verzeichnis `/tmp/opencode/include-analysis/` erzeugt; die unten angegebenen Befehle reproduzieren die Messungen.
**Kennzeichnung:** Alle Zahlen in den Abschnitten 1–8 sind **Baseline (vor Optimierung)**, Stand `e836f36`, und bleiben unverändert. Abschnitt 9 enthält die Werte **Nach Optimierung**, Stand `b3fbbe7`.

---

## 1. Zusammenfassung

**Baseline (vor Optimierung), Stand `e836f36`.** Die folgenden Punkte beschreiben den Ausgangszustand; die gemessenen Ergebnisse nach der Optimierung stehen in Abschnitt 9.

- Die Include-Struktur wird von **projektinternen Headern** und vendored Bibliotheken dominiert, nicht von der Anzahl der direkten `#include`-Zeilen: 37 Compile-Kommandos öffnen insgesamt **17.089 Header-Zeilen** bzw. **12.948 eindeutige Header**; im Mittel **349,9 eindeutige Header pro TU**, aber nur **4,7 projektinterne Header pro TU**.
- `Config.h` ist der zentrale Knoten: **29/37 TUs** enthalten es. Ein Mini-TU, das nur `Config.h` einbindet, öffnet **280 eindeutige Header**; `MonitorEngine.h` öffnet **423**, `WebServer.h` **409**. Damit liegt der Kostenfaktor im Header-Graphen, nicht in einzelnen Includes.
- Präprozessor vs. Kompilierung (3 Stichproben, Median): 0,274–0,345 s vs. 1,489–2,706 s — das 5,3- bis 7,8-Fache. Clang `-ftime-trace` zeigt, dass **64,8–70,2 % der Frontend-Zeit** auf `Source`-Intervalle (geöffnete Dateien) entfallen; `-ftime-report` zeigt **Frontend-Anteile von 62,5–91,4 %** an der Gesamtzeit.
- `clang-include-cleaner` schlägt **79 Einfügungen und 7 Entfernungen** vor. Als echte Entfernungskandidaten verifiziert: `<fstream>` in `AlertManager.cpp` (nur Windows-Pfad), `<utility>` in `AlertDetector.cpp`, `<fcntl.h>`/`<unistd.h>` in `WebServer.cpp` (keine direkte POSIX-Nutzung) sowie ein ungenutztes `AlertManager.h` in `tests/test_alert_detector.cpp`.
- Die cpplint-Regel `build/include_what_you_use` ist **rein textuell**: sie prüft nur die `#include`-Zeilen *derselben Datei* und öffnet keine Header (`cpplint.py:7018-7034`). Sie akzeptiert keine transitiven Includes, kennt aber auch `<string_view>`, `<optional>`, `<chrono>`, `<filesystem>`, `memcpy` und verschachtelte `std::shared_ptr` nicht.
- **Hypothese („die Regel erzwingt suboptimale Includes“): teilweise bestätigt im engen mechanischen Sinn, aber widerlegt als Erklärung für Kompilierzeit.** Die Regel verhindert das Ersetzen eines direkten STL-Includes durch ein transitiv verfügbares — das ist aber korrekte IWYU-Praxis. Forward Declarations für projektinterne Typen sind der Regel vollständig unsichtbar; die sechs untersuchten Projekt-Header haben **0 Findings**. Die gemessenen 280–423 Header pro Public Header entstehen durch projektinterne Header-Abhängigkeiten, die cpplint nie prüft.
- **Empfehlung:** Regel **beibehalten**. Keine globale Deaktivierung. Ergänzend: echte Entfernungskandidaten fixen, `Config.h` entkoppeln, `misc-include-cleaner` als semantisches Ergänzungswerkzeug erwägen (in `.clang-tidy` derzeit deaktiviert), und die Header-Fan-out-Reduktion als eigenes Follow-up planen.

**Einordnung:** Messwerte sind Tatsachen; Aussagen zu Ursache/Wirkung sind als *Schlussfolgerung* markiert; nicht reproduzierte Annahmen als *unbestätigt*.

---

## 2. Ausgangslage

### 2.1 Toolchain und Build-Konfiguration

| Item | Wert / Quelle |
|---|---|
| Compiler | Debian clang 22.1.8 (`clang++ --version`) |
| Build | CMake 4.4.5, Ninja 1.12.1 |
| Compile DB | `out/compile_commands.json`, **37 Einträge / 36 eindeutige SUs** (`src/app/cli.cpp` doppelt) |
| Build-Typ | `CMAKE_BUILD_TYPE` leer; `cmake/SetupCompiler.cmake` setzt `-g2`, `-std=gnu++20`, die Warnflags und `-Werror` |
| Include-Pfade | `-I/workspaces/pinghq/src -I/workspaces/pinghq/out -isystem .../vcpkg_installed/x64-linux/include` |
| Analysewerkzeuge | `-H`, `-M`, `-MM`, `-E -P`, `-c`, `-ftime-trace=… -ftime-trace-granularity=100 -ftime-trace-verbose`, `-ftime-report`, `clang-include-cleaner`, `clangd`, `cppcheck`, `cpplint` 2.0.2. IWYU ist **nicht installiert**. |

### 2.2 Gemessene Include-Mengen — **Baseline (vor Optimierung)**

Methode: exakte Compile-DB-Flags, `-o`/`-c` und Source-Operand entfernt, dann `-fsyntax-only -H` (stderr) sowie `-M` / `-MM` (stdout). Alle 37 Läufe rc=0.

| Metrik über 37 Kommandos | Summe | min | max | Mittel | Median |
|---|---:|---:|---:|---:|---:|
| `-H`-Zeilen (geöffnet inkl. Wiederholungen) | 17.089 | 344 | 656 | 461,9 | 419 |
| eindeutig geöffnete Header | 12.948 | 270 | 479 | 349,9 | 321 |
| projektinterne (`src/`) Header-Vorkommen | 175 | 0 | 14 | 4,7 | 4 |
| `-M`-Abhängigkeiten | 12.983 | 270 | 481 | 350,9 | 322 |
| `-MM`-Abhängigkeiten (nicht-system) | 189 | 0 | 14 | 5,1 | 4 |
| direkte `#include`-Direktiven im TU | 385 | 1 | 24 | 10,4 | 9 |

Maximale Include-Tiefe: **19**. Eindeutige Header pro TU nach Kategorie (Mittel): libstdc++/GCC **196,2**, System-C/POSIX **132,0**, Clang-Ressource **15,6**, `src/` **4,7**, Build/vcpkg **1,1**.

Die 385 direkten Includes verwenden **81** verschiedene Schreibweisen; häufigste: `string` (29), `chrono` (20), `catch2/catch_test_macros.hpp` (20), `core/config/Config.h` (19), `vector` (16), `filesystem`/`string_view`/`memory` (je 14).

Repräsentative TUs (`-H` gesamt / eindeutig / `-M` / `-MM` / direkte Direktiven): `WebServer.cpp` 556/420/421/9/23; `Config.cpp` 573/420/422/1/15; `StatusRenderer.cpp` 446/332/333/6/17; `Checker.cpp` 520/394/395/3/10.

**Schlussfolgerung:** `-M` ≈ `-H` eindeutig; die kleine Differenz sind bedingte/inaktive Header aus `-M`. Die hohe Zahl eindeutiger Header kommt fast vollständig aus Standardbibliothek und Systemheadern, nicht aus projektinternen Includes.

### 2.3 Projekt-Header mit der größten Reichweite — **Baseline (vor Optimierung)**

Auftreten in den 37 TUs (aus `-H`, `-MM` und `-M` stimmen überein): `Config.h` **29**, `CheckResult.h` 24, `Storage.h` 21, `SqliteDb.h` 16, `IncidentManager.h` 12, `AuthManager.h`/`StatusRenderer.h` je 10, `AlertManager.h`/`TaskQueue.h` je 9, `WebServer.h` 8, `Scheduler.h` 7, `MonitorEngine.h` 5. Jeder Projekt-Header wird pro TU höchstens einmal geöffnet (Include-Guards wirken).

Fan-out-Messung: Mini-TU mit genau einem `#include "<Header>"`, gleiche Flags, `-fsyntax-only -H`. Leeres Mini-TU öffnet **0** Header; `#include <string>` öffnet **160**.

| Header | eindeutig geöffnete Header | projektinterne Opens | max. Tiefe |
|---|---:|---:|---:|
| `src/core/monitor/MonitorEngine.h` | 423 | 12 | 17 |
| `src/core/web/WebServer.h` | 409 | 8 | 16 |
| `simdjson.h` (vendored, `-Wno-error`-Lauf) | 386 | 0 | 19 |
| `src/core/scheduler/Scheduler.h` | 310 | 2 | 17 |
| `src/core/alert/AlertDetector.h` | 305 | 5 | 17 |
| `src/core/alert/AlertManager.h` | 297 | 2 | 17 |
| `src/core/queue/TaskQueue.h` | 297 | 2 | 17 |
| `src/core/auth/AuthManager.h` | 289 | 1 | 19 |
| `src/core/incident/IncidentManager.h` | 285 | 5 | 19 |
| `src/core/storage/Storage.h` | 283 | 3 | 17 |
| `src/core/check/Checker.h` | 282 | 3 | 19 |
| `src/core/config/Config.h` | 280 | 1 | 18 |
| `mongoose.h` (vendored) | 196 | 0 | 13 |
| `sqlite3.h` (vendored) | 9 | 0 | 3 |

*Einschränkung:* Mini-TU-Fan-outs sind **obere Schranken**; in echten TUs sind viele Header durch vorherige Includes bereits erfüllt. Der erste `simdjson.h`-Lauf endete rc=1 wegen `-Werror -Wsign-conversion` in Vendored-Code; der identische Lauf mit `-Wno-error` ergab dieselbe Zahl (386).

### 2.3a Zeitmessung: Präprozessor, `-ftime-trace`, `-ftime-report` — **Baseline (vor Optimierung)**

Wall-Clock (3 Stichproben pro Zelle, warmer Cache, Bash `TIMEFORMAT="%R"`; `/usr/bin/time` ist nicht installiert):

| TU | `-E -P` Median (Spanne) s | `-c` Median (Spanne) s | Verhältnis |
|---|---:|---:|---:|
| WebServer.cpp | 0,274 (0,270–0,276) | 1,754 (1,748–1,764) | 6,4× |
| Config.cpp | 0,345 (0,342–0,355) | 2,706 (2,692–2,746) | 7,8× |
| StatusRenderer.cpp | 0,298 (0,298–0,300) | 1,599 (1,568–1,648) | 5,4× |
| Checker.cpp | 0,282 (0,279–0,290) | 1,489 (1,484–1,496) | 5,3× |

Clang `-ftime-trace` mit exakt `-ftime-trace=<datei>.json -ftime-trace-granularity=100 -ftime-trace-verbose` (je TU **eine** Messung). Clang 22 emittiert **kein Event namens `Include`**; Include-Zeit steckt in `Source`-b/e-Paaren mit Dateipfad in `args.detail`:

| TU | `Total Frontend` ms | `Source`-Paare | Source-Selbstzeit gesamt ms | Anteil Frontend |
|---|---:|---:|---:|---:|
| WebServer.cpp | 1706,420 | 327 | 1119,684 | 65,6 % |
| Config.cpp | 2475,418 | 379 | 1604,123 | 64,8 % |
| Checker.cpp | 1482,230 | 296 | 1037,981 | 70,0 % |
| StatusRenderer.cpp | 1636,773 | 298 | 1148,293 | 70,2 % |

Top-Includes nach Selbstzeit (Einzelmessungen): `simdjson.h` in `Config.cpp` **632,843 ms**; `c++/16/format` in `WebServer.cpp` 143,538 ms; `format` in `StatusRenderer.cpp` 143,191 ms; `format` in `Checker.cpp` 126,128 ms; `chrono` in `StatusRenderer.cpp` 115,167 ms. Wiederholung WebServer: `Total Frontend` 1807,029 ms vs. 1706,420 ms — **die ms-Werte sind Stichproben, keine Mittelwerte**.

`-ftime-report` (LLVM-Phasen, **andere** Einzelmessungen, nicht mit `-ftime-trace` gleichzusetzen):

| TU | Gesamt CPU / Wall | Front end (Wall) | Maschinencode | LLVM-IR |
|---|---:|---:|---:|---:|
| WebServer.cpp | 1,7379 / 1,8891 s | 1,4907 s (78,9 %) | 0,2738 s | 0,1115 s |
| Config.cpp | 3,0486 / 3,2299 s | 2,0179 s (62,5 %) | 0,8394 s | 0,3189 s |
| Checker.cpp | 1,3197 / 1,4925 s | 1,3634 s (91,4 %) | 0,0751 s | 0,0495 s |
| StatusRenderer.cpp | 1,3758 / 1,5555 s | 1,4168 s (91,1 %) | 0,0767 s | 0,0581 s |

`-ftime-report` misst Compilerphasen inkl. Backend/Optimizer; `-ftime-trace` misst Frontend-/Include-Ereignisse. Die unterschiedlichen Zahlen (z. B. 1490,7 ms vs. 1706,4 ms Frontend bei WebServer) stammen aus verschiedenen Läufen mit unterschiedlichem Instrumentierungs-Overhead und sind **kein Beleg für einen Fehler oder eine bestimmte Optimierung**.

### 2.4 `clang-include-cleaner` — **Baseline (vor Optimierung)**

Befehl: `clang-include-cleaner -p /workspaces/pinghq/out --print=changes` (ohne `--edit`) für alle 37 Einträge; alle rc=0. Ergebnis: **79 Einfügungen, 7 Entfernungen** in 6 TUs (der doppelte `cli.cpp`-Eintrag zählt doppelt).

Verifizierte Entfernungsvorschläge:

| Datei:Zeile | Vorschlag |
|---|---|
| `src/core/alert/AlertManager.cpp:14` | `<fstream>` |
| `src/core/alert/AlertDetector.cpp:11` | `<utility>` |
| `src/core/web/WebServer.cpp:31` | `<fcntl.h>` |
| `src/core/web/WebServer.cpp:32` | `<unistd.h>` |
| `tests/test_alert.cpp:24` | `<unistd.h>` |
| `tests/test_alert_detector.cpp:10` | `"core/alert/AlertManager.h"` |
| `tests/test_engine_alert.cpp:25` | `<unistd.h>` |

Typische Einfügungen: `<mutex>`/`<thread>` in `AlertManager.cpp`, `<mongoose.h>`/`Config.h`/`AuthManager.h` in `WebServer.cpp`, `"core/config/Config.h"` in 8 TUs. Das sind IWYU-Empfehlungen, **kein Beweis für toten Code**: `<fstream>` wird unter Windows benötigt, `<unistd.h>` in Tests kann bewusst-portabel sein.

---

## 3. Messmethodik (reproduzierbar)

Alle Rohdaten und Skripte: `/tmp/opencode/include-analysis/` (Session-Artefakte). Die exakten Compiler-Flags sind in §9.6 aufgeführt; in den Beispielen unten steht dafür `Flags wie in §9.6`. Wichtige Befehle:

```bash
# 1. Compile-Database-Einträge
python3 -c "import json;d=json.load(open('out/compile_commands.json'));print(len(d))"

# 2. Header-Traces und Abhängigkeiten (pro TU, Flags aus compile_commands.json)
clang++ Flags wie in §9.6 -fsyntax-only -H <src> 2>raw/H_NN.txt
clang++ Flags wie in §9.6 -M  <src> >raw/M_NN.d
clang++ Flags wie in §9.6 -MM <src> >raw/MM_NN.d

# 3. Fan-out eines Headers
printf '#include "</abs/pfad/zu/header.h>"\nint main(){}\n' > tiny.cpp
clang++ Flags wie in §9.6 -fsyntax-only -H tiny.cpp 2>raw/fanout_<name>.txt

# 4. Wall-Clock
TIMEFORMAT='%R'; time clang++ Flags wie in §9.6 -E -P <src> >/dev/null
TIMEFORMAT='%R'; time clang++ Flags wie in §9.6 -c <src> -o /tmp/x.o

# 5. Frontend-/Include-Zeit
clang++ Flags wie in §9.6 -c <src> -o /tmp/x.o \
  -ftime-trace=/tmp/ftime/<tu>.json \
  -ftime-trace-granularity=100 \
  -ftime-trace-verbose

# 6. Compilerphasen
clang++ Flags wie in §9.6 -ftime-report -c <src> -o /tmp/x.o 2>ftime-report/<tu>.txt

# 7. Semantische Include-Analyse
clang-include-cleaner -p out --print=changes

# 8. cpplint (exakt wie build-tools/cpplint.sh)
/tmp/opencode/cpplint-venv/bin/python \
  /tmp/opencode/cpplint-venv/lib/python3.13/site-packages/cpplint.py \
  --config=CPPLINT.cfg --recursive src tests >cpplint.log 2>cpplint_error.log
```

Skripte: `scripts/{measure,aggregate,fanout_baseline,timing,include_cleaner,summary_stats,ftime,ftime_report}.py`; CSVs: `data/*.csv`; Roh-Traces: `raw/`; JSON: `ftime/`; `-ftime-report`-Ausgaben: `ftime-report/`. ** reproducedコマンド und Zahlen liegen dort, nicht im Repo.**

---

## 4. Optimierungspotenzial

**Baseline (vor Optimierung).** Die folgende Kandidatenliste ist der Ausgangszustand (`e836f36`); was davon umgesetzt wurde und mit welchem gemessenen Ergebnis steht in Abschnitt 9.

| # | Kandidat (Beleg) | Erwarteter Nutzen | Nachteil / Risiko | Einordnung |
|---|---|---|---|---|
| 1 | `<fstream>` in `AlertManager.cpp:14` entfernen oder bedingt einbinden — laut `clang-include-cleaner` unter Linux ungenutzt; nur Windows-Pfad `AlertManager.cpp:140-146` nutzt es. | Gering (ein Header, aber `fstream` ist schwer). | Windows-Build bricht, wenn nicht `#ifdef`-geschützt. | Verifiziert; plattformabhängig. |
| 2 | `<utility>` in `AlertDetector.cpp:11` entfernen (kein `std::move`/`std::pair`). | Gering. | Keiner bekannt. | Verifiziert. |
| 3 | `<fcntl.h>`/`<unistd.h>` in `WebServer.cpp:31-32` entfernen (keine direkte POSIX-Nutzung; `mongoose.h` liefert sie transitiv). | Gering–mittel. | Portabilitätspflege; spätere direkte Nutzung würde Include erneut erfordern. | Verifiziert für Linux-Konfiguration. |
| 4 | `tests/test_alert_detector.cpp:10` Include von `AlertManager.h` entfernen (`AlertDetector.h:11` liefert es bereits). | Gering; sauberere Testabhängigkeiten. | Keiner. | Verifiziert. |
| 5 | `Config.h` entkoppeln: `TaskQueue.h:16` und `Scheduler.h:16` brauchen nur `Service`; `CheckResult.h`, `ServiceStatus` und `CheckType` in eigene kleine Header auslagern. `Config.h` steckt in 29/37 TUs, Mini-TU-Fan-out 280. | **Hoch**: weniger transitive Abhängigkeiten für viele TUs. | Neue Header/Dateien; Umbau von Includes; muss mit IWYU-Regeln und include-cleaner abgeglichen werden. | *Schlussfolgerung* aus Messung; nicht ausprobiert. |
| 6 | `MonitorEngine.h` (423 Header Fan-out) und `WebServer.h` (409) entschlacken: aktuelle Member sind大多 by-value (`WebServer.h:50-61`, `MonitorEngine.h:57-66`), daher sind Complete Types nötig. Entkopplung nur über Pimpl/Indirektion. | Mittel–hoch, aber aufwendig. | Pimpl ändert Besitz-/Lebensdauerstruktur und Allokationsverhalten (Low-Power-Ziel). | *Schlussfolgerung*; Architekturentscheidung. |
| 7 | Eigen-Header in `.cpp` direkt includieren, statt sich auf den TU-eigenen Header zu verlassen — incl.-cleaner fordert z. B. `AlertManager.h` in `AlertDetector.cpp`, `CheckResult.h`/`Config.h` in `Checker.cpp`/`Storage.cpp`. | Erhöht Robustheit bei Header-Änderungen. | Mehr Includes, potenziell *mehr* Präprozessorarbeit — widerspricht Ziel 1. | *Konfliktfall*; siehe Abschnitt 6. |
| 8 | `.clang-tidy` `-misc-include-cleaner` aktivieren (derzeit explizit deaktiviert, `.clang-tidy:36`). | Semantische Erkennung von modernen Headern und Forward-Declaration-Möglichkeiten; ergänzt cpplint. | Neue Findings/CI-Aufwand; clang-tidy-Lauf teurer als cpplint. | Vorschlag, nicht gemessen. |

*Nicht gemessen / unbestätigt:* ob das Entfernen der unter 1–4 genannten Includes die Gesamt-Kompilierzeit messbar senkt. Dafür wäre ein A/B-Build mit identischen Flags und mehreren Wiederholungen nötig.

---

## 5. cpplint-Analyse: `build/include_what_you_use`

**Baseline (vor Optimierung).** Die cpplint-Analyse wurde nicht verändert; die Regel bleibt in Kraft (siehe Abschnitt 7).

### 5.1 Eingesetzte Version und Implementierung

- Version **2.0.2** (`cpplint.__VERSION__`), Quelle `/tmp/opencode/cpplint-venv/lib/python3.13/site-packages/cpplint.py` (7884 Zeilen), Python 3.13.5.
- Projekt-Konfiguration `CPPLINT.cfg`: `set noparent` (Zeile 2), `linelength=120`, `includeorder=standardcfirst`, `filter=+build/include_what_you_use` (Zeile 15), `filter=-build/c++11`/`-build/c++17` (21–22), `filter=-build/include_order` (24). `build-tools/cpplint.sh` leitet findings nach `cpplint_error.log` um und nutzt `|| true` — **Findings brechen den Build nicht ab**.
- Einstieg: `cpplint.py:7414` ruft `CheckForIncludeWhatYouUse` **einmal pro Datei** auf; Funktion `cpplint.py:6964-7034`.
- Symboltabellen: `cpplint.py:6693-6862` (Templates, Maybe-Templates, Types/Objects, Functions). Enthalten sind z. B. `string`, `vector`, `unique_ptr`, `map`, `printf`; **nicht** enthalten: `string_view`, `optional`, `array`, `filesystem`, `chrono`, `atomic`, `thread`, `cstdint`, `memcpy`.
- satisfaction set: `cpplint.py:7018-7019` baut ein Dictionary **nur aus den `#include`-Zeilen derselben Datei**. `cpplint.py:7022-7034` meldet, wenn ein benötigter Header dort fehlt. Es wird **keine Datei geöffnet**, kein Include-Pfad gesucht, keine Compile-DB konsultiert. Spezialfall: `<stdio.h>` befriedigt `<cstdio>` (`7025-7027`).
- Regex-Details: Funktionen brauchen `(` plus mindestens ein Zeichen danach (`6898-6905`); Templates brauchen `<` (`6879-6889`); Namespace-Guard `6995-6999`, `7012-7016`; `if "<" not in line: continue` (`7005-7007`).

**Zielsetzung:** Die Regel prüft IWYU-artig, aber rein textuell, ob für erkannte STL-Symbole ein direkter Include in *derselben Datei* steht. Sie ist bewusst unvollständig ("identify places that *may* be non-compliant", `cpplint.py:33-37`).

### 5.2 Offizielle Dokumentation (abgerufen)

- https://raw.githubusercontent.com/cpplint/cpplint/develop/README.rst — cpplint prüft Style nach Google C++ Style Guide.
- https://raw.githubusercontent.com/cpplint/cpplint/develop/CHANGELOG.rst — 2.0.0 (2024-10-06): *"build/include-what-you-use no longer supports transitive headers from the header for the current module for parity with the style guide"*; 2.0.1: C-Header-Spezialfall `<stdio.h>` ↔ `<cstdio>`.
- https://google.github.io/styleguide/cppguide.html — *"Do not rely on transitive inclusions … foo.cc should include bar.h if it uses a symbol from it even if foo.h includes bar.h."* und *"Avoid using forward declarations where possible … If your best engineering judgment is that a forward declaration is a better way to fix a slowdown, exercise that judgment and use a forward declaration."*

Alle drei Abrufe waren erfolgreich. **Nicht verwechselt mit IWYU:** `include-what-you-use`/`iwyu` sind auf diesem System nicht installiert; die Experimente nutzen ausschließlich cpplint 2.0.2.

### 5.3 Kontrollierte Experimente

Runner: `/tmp/opencode/include-analysis/experiments/run.sh`; Rohausgaben `results.txt` und `t*.stdout/.stderr`.

| Experiment | Ergebnis (gemessen) |
|---|---|
| `t1` Header nutzt `std::string` nur transitiv | **Findung**: `Add #include <string> for string` |
| `t2` `std::unique_ptr` mit Forward Decl von `Widget` | **Findung**: `Add #include <memory> for unique_ptr<>` — korrekt, `std::` darf nicht forward-deklariert werden |
| `t3` `.cpp` nutzt `std::vector` transitiv | **Findung**: `Add #include <vector> for vector<>` |
| `t4`/`t13` `std::string_view` mit/ohne Include | **keine Findung** — Symbol nicht in Tabellen |
| `t5` `class Widget;` + `Widget*`/Referenz | **keine Findung** — Forward Declarations sind unsichtbar |
| `t6` `memcpy` ohne `<cstring>` | keine Findung (Fehlalarm negativ) |
| `t7` Klasse `string` in `namespace foo` | **Fehlalarm**: Findung an der Deklarationszeile |
| `t8` `class unique_ptr;` ohne `<` | keine Findung (Template-Regex braucht `<`) |
| `t11` `printf` mit `<stdio.h>` | keine Findung (C-Header-Spezialfall) |
| `t12` `std::optional`/`std::array` | keine Findung |
| `t15` `foo::string` | keine Findung (Namespace-Guard wirkt) |
| `t16` `std::vector<std::shared_ptr<int>>` ohne Includes | nur `<vector>` gefunden, `<memory>` **übersehen** |
| `t17` `NOLINT(build/include_what_you_use)` | Findung unterdrückt |

Filter-Reihenfolge (gemessen): eine dateibezogene `filter=-build/include_what_you_use:<file>` muss **vor** Zeile 15 (`+`) stehen, sonst gewinnt das `+` (cpplint wendet Filter in umgekehrter Reihenfolge an, `cpplint.py:7510-7513`).

### 5.4 Anwendung auf echte Projekt-Header

Baseline (vor Optimierung, gemessen): `Config.h`, `Storage.h`, `WebServer.h`, `AlertManager.h`, `AuthManager.h`, `MonitorEngine.h` → **0 Findings jeglicher Kategorie**.

Counterfactual (Kopien unter `experiments/counterfactual/`, Repo unverändert): Entfernen von `<string>`, `<vector>`, `<map>`, `<queue>`, `<unordered_map>` erzeugt die erwarteten Findungen (z. B. `cf_auth.h:44`: `<map>`, `<string>`, `<vector>`; `cf_webserver.h:49`: `<string>`; `cf_monitor.h:63`: `<string>`, `<unordered_map>`). Entfernen von `<memory>`, `<optional>`, `<string_view>`, `<chrono>`, `<filesystem>` erzeugt **keine** Findung, obwohl die Header diese Typen weiterhin verwenden (z. B. `Config.h:95` `std::vector<std::shared_ptr<Service>>`, `WebServer.h:42,55-57`, `AlertManager.h:52-53`). Das sind gemessene **False Negatives**.

`AuthManager.h:15` (`class SqliteDb;`) und die `Storage&`/`Config const&`-Parameter in `WebServer.h:27,35` bzw. `MonitorEngine.h:35` zeigen: Forward Declarations für projektinterne Typen sind cpplint-sichtbar **egal**.

---

## 6. Konfliktanalyse: Optimierung vs. cpplint-Regel

**Baseline (vor Optimierung).** Die Konfliktanalyse bezieht sich auf den Ausgangszustand.

**Direkter Konflikt (gemessen, eng begrenzt):** Für die ~30 bekannten Symbole verlangt cpplint den direkten Include in derselben Datei. Ein „Remove transitive include, rely on own header"-Umbau würde z. B. in `Storage.cpp` (`CheckResult.h`/`Config.h` aus `Storage.h`) oder `AlertDetector.cpp` (`AlertManager.h` aus `AlertDetector.h`) zu Findungen führen. Das betrifft genau die in Abschnitt 4 Nr. 7 genannte Strategie.

**Aber:**
1. Die verlangten Includes sind die von der Style-Guide geforderten direkten Includes; die sechs geprüften Projekt-Header haben 0 Findings — die Regel verlangt hier nichts Zusätzliches.
2. Forward Declarations für eigene Typen — das eigentliche Mittel gegen Header-Kopplung — sind der Regel unsichtbar (E5, `AuthManager.h:15`).
3. `std::` darf nicht forward-deklariert werden (UB); `<memory>` für `unique_ptr` zu verlangen ist korrekt.
4. Die Regel hat **mehr blinde Flecken als Fehlalarme**: `<string_view>`, `<optional>`, `<array>`, `<filesystem>`, `<chrono>`, `atomic`, `thread`, `cstdint`, `memcpy`, verschachtelte `shared_ptr`. Sie kann also weder für die gute noch für die schlechte Include-Hygiene in diesen Bereichen verantwortlich gemacht werden.
5. `build-tools/cpplint.sh` nutzt `|| true`; Findings sind Warnungen, kein Build-Gate.
6. Die gemessenen 280–423 Header pro Public Header kommen aus dem Projekt-Header-Graphen (`WebServer.h:14-20`, `MonitorEngine.h:15-21`), den cpplint **nie öffnet**. Der Flaschenhals liegt außerhalb der Regel.

**Einziger relevanter Fehlalarm:** `namespace foo { class string {}; }` wird als `std::string` fehlinterpretiert (t7). Im Projekt kommt das nicht vor.

**Schlussfolgerung:** Die Hypothese ist im engen mechanischen Sinn **teilweise bestätigt**, aber als Erklärung für Kompilierzeit und Kopplung **widerlegt**. Eine sinnvolle Optimierung wird durch die Regel nicht blockiert, solange man bei Projekt-Typen forward-deklariert und bei `std::`-Typen direkt includiert.

---

## 7. Empfehlung

**Baseline-Empfehlung (vor Optimierung, `e836f36`).** Die Liste 1–7 ist unverändert erhalten; die aktualisierte, an den Messergebnissen ausgerichtete Empfehlung folgt direkt danach.

1. **Regel beibehalten.** Keine globale Deaktivierung (`filter=-build/include_what_you_use`). Sie ist billig, deckt korrekt die klassischen STL-Symbole ab und bricht den Build nicht ab.
2. **Keine pauschale NOLINT-Policy.** `NOLINT` funktioniert (t17), muss aber an der *Verwendungszeile* stehen und ist für Einzelfälle gedacht (z. B. t7-artige Namenskonflikte), nicht als Ersatz für Include-Hygiene.
3. **Datei-bezogene Filter nur gezielt** und vor der `+`-Zeile in `CPPLINT.cfg` einsetzen, falls ein konkreter Fall unlösbar ist; danach `build-tools/cpplint.sh` erneut laufen lassen und `cpplint_error.log` vergleichen.
4. **Echte Entfernungskandidaten zuerst** umsetzen (Abschnitt 4 Nr. 1–4), mit plattformgerechten `#ifdef`s, dann erneut messen.
5. **Strukturelles Follow-up:** `Config.h` in kleinere Header zerlegen (Nr. 5) und die Aggregat-Header `MonitorEngine.h`/`WebServer.h` mit Pimpl/Indirektion prüfen (Nr. 6). Das ist der eigentliche Hebel für Präprozessorzeit — nicht die cpplint-Regel.
6. **Semantisches Ergänzungswerkzeug prüfen:** `misc-include-cleaner` ist in `.clang-tidy:36` deaktiviert. Eine gezielte Aktivierung (eigenes Follow-up, nicht automatisch) würde moderne Header und Forward-Declaration-Chancen besser erfassen als cpplint.
7. **Nicht vorschnell optimieren:** Die Zeitmessungen sind Stichproben. Vor und nach strukturellen Änderungen sollten identische Befehle mehrfach wiederholt undMedian/ Spanne dokumentiert werden.

### Aktualisierte Empfehlung (nach Optimierung, 2026-11-30, gemessen)

Die Punkte 1–3 der Baseline-Empfehlung gelten weiterhin unverändert: die cpplint-Regel `build/include_what_you_use` bleibt beibehalten, keine pauschale `NOLINT`-Policy, datei-bezogene Filter nur gezielt. Die Punkte 4–6 sind inzwischen umgesetzt; das Ergebnis ist in Abschnitt 9 gemessen:

4. **Erledigt:** die vier verifizierten Entfernungskandidaten (Abschnitt 4 Nr. 1–4) wurden plattformgerecht angewendet (Commit `03268c9`). `clang-include-cleaner` schlägt sie entsprechend nicht mehr vor.
5. **Teilweise erledigt:** der `Config.h`-Split ist für `Service.h` umgesetzt (Commit `b6a9aea`). Gemessen: `Service.h` 217 eindeutige Header vs. `Config.h` 281; `Checker.h` 282 → 219, `TaskQueue.h` 297 → 274, `Storage.h` 283 → 260, `Scheduler.h` 310 → 302 (Abschnitt 9.2). `Config.h` bleibt mit 281 der zentrale Knoten; die Aggregat-Header `MonitorEngine.h`/`WebServer.h` mit Pimpl/Indirektion sind **weiterhin offenes Follow-up**.
6. **Erledigt:** `misc-include-cleaner` ist aktiviert (Commit `6a739a5`). 100 Findings wurden dokumentiert, keine automatisch angewendet (Abschnitt 9.5).
7. **Neu, aufgrund der Messung:** keine automatischen Einfügungen aus `clang-include-cleaner`/`misc-include-cleaner` übernehmen — die 98 Einfügungsvorschläge (nach Optimierung) enthalten in 23 TUs einen direkten `Service.h`-Include und würden die Include-Reduktion teilweise rückgängig machen. Stattdessen die 8 neuen Entfernungsvorschläge (`Config.h` → `Service.h`) in einem separaten, von QA begleiteten Slice prüfen.
8. **Zeitaussagen weiterhin vorsichtig:** `Checker.cpp` (0,279–0,290 → 0,265–0,269 s; Median −6 %) und geringfügig `Config.cpp` (0,342–0,355 → 0,338–0,341 s) zeigen disjunkte Spannen, während `WebServer.cpp` und `StatusRenderer.cpp` überlappende Spannen haben; bei n=3 und ohne Signifikanztest ist ein eindeutiger Kompilierzeitgewinn **nicht robust belegbar** (Abschnitt 9.3). Vor weiteren Optimierungen identische Befehle wiederholen und Median/Spanne dokumentieren.

---

## 8. Quellen und Belege

**Baseline (vor Optimierung).** Die folgenden Artefakte stammen überwiegend aus der Baseline-Messung (`e836f36`); die Artefakte der Nachmessung sind in Abschnitt 9.6 aufgeführt.

**Lokale Artefakte (Session):**
- `/tmp/opencode/include-analysis/report.md` — Messbericht mit `-H`/`-M`/`-MM`, Fan-out, Timing, `-ftime-trace`, `-ftime-report`, clang-include-cleaner.
- `/tmp/opencode/include-analysis/commands.txt`, `scripts/*.py`, `data/*.csv`, `raw/*`, `ftime/*.json`, `ftime-report/*.txt`.
- `/tmp/opencode/include-analysis/cpplint-rule.md`, `experiments/results.txt`, `experiments/counterfactual/results.txt`.
- `/tmp/opencode/cpplint-venv/lib/python3.13/site-packages/cpplint.py` — zentrale Zeilen: 33–37, 411–415, 309, 5690–5806, 6693–6862, 6864–6905, 6964–7034, 7323–7352, 7414, 7510–7513.
- `/workspaces/pinghq/CPPLINT.cfg` (Zeilen 2, 15, 21–22, 24), `build-tools/cpplint.sh` (Zeile 37), `.clang-tidy:36`, `out/compile_commands.json`.

**Betroffene Projektdateien (Belege):**
- `src/core/config/Config.h:17-103` (`Service`, `Config`, `AlertConfig`), `Config.h:95` (`vector<shared_ptr<Service>>`).
- `src/core/queue/TaskQueue.h:16`, `src/core/scheduler/Scheduler.h:16` (Include von `Config.h`).
- `src/core/web/WebServer.h:14-20,27,35,42,50-61`; `src/core/monitor/MonitorEngine.h:15-21,35,57-66`.
- `src/core/storage/Storage.h:9-14,19-24,35-49`; `src/core/storage/Storage.cpp:27,73`.
- `src/core/alert/AlertManager.cpp:14,140-146`; `src/core/alert/AlertManager.h:9,11,12,52-53`.
- `src/core/alert/AlertDetector.cpp:11`; `src/core/check/Checker.cpp` (Include von `CheckResult.h`/`Config.h`).
- `src/core/auth/AuthManager.h:7-15,33-49`; `src/core/check/CheckResult.h`.
- `src/app/main.cpp` (`extern "C"`-NOLINT), `tests/test_alert_detector.cpp:10`.

**Externe Quellen:**
- https://raw.githubusercontent.com/cpplint/cpplint/develop/README.rst
- https://raw.githubusercontent.com/cpplint/cpplint/develop/CHANGELOG.rst (2.0.0, 2.0.1)
- https://google.github.io/styleguide/cppguide.html („Include What You Use“, Forward Declarations)
- Clang 22 `-help`-Ausgaben für `-ftime-trace`, `-ftime-trace-granularity`, `-ftime-trace-verbose` (im Bericht des Mess-Agenten dokumentiert).

**Baseline (vor Optimierung) — unbestätigt / explizit nicht behauptet:** kein A/B-Build mit identischen Flags nach Entfernung der Kandidaten; keine statistische Signifikanz der Zeitmessungen; kein Windows-Build zur Prüfung von `<fstream>`/`%`-Pfaden; keine Messung der Auswirkung einer aktivierten `misc-include-cleaner`-Prüfung. (Der letzte Punkt ist in Abschnitt 9.5 inzwischen teilweise eingeholt; die übrigen Punkte bleiben offen.)

---

## 9. Nach Optimierung (2026-11-30)

**Messdatum:** 2026-11-30. **Repo-Stand bei der Messung:** Branch `feature/include-cleanup`, Messungen bei `b3fbbe7` durchgeführt (Tasks 1–3: `b6a9aea`, `03268c9`, `6a739a5`, `b3fbbe7`). **Vergleichs-Baseline:** `e836f36` (`main`), Abschnitte 1–8. Alle Werte in diesem Abschnitt sind **Nach Optimierung**; die Baseline-Werte stehen unverändert in den Abschnitten 1–8.

### 9.1 Umgesetzte Änderungen (Kontext der Messung)

- Neuer Header `src/core/config/Service.h` mit `CheckType`, `ServiceStatus`, `struct Service`; `Config.h` includiert ihn weiterhin, sodass keine bisher aus `Config.h` kommenden Typen verloren gehen.
- `TaskQueue.h`, `Scheduler.h`, `Storage.h`, `Checker.h` includieren jetzt `Service.h` statt `Config.h`.
- Vier verifizierte Include-Stellen entfernt: `<fstream>` in `AlertManager.cpp` (nur Windows-Pfad, jetzt unter `#ifdef _WIN32`), `<utility>` in `AlertDetector.cpp`, `<fcntl.h>`/`<unistd.h>` in `WebServer.cpp` und `"core/alert/AlertManager.h"` in `tests/test_alert_detector.cpp`.
- `.clang-tidy`: Eintrag `-misc-include-cleaner,` entfernt; `misc-include-cleaner` ist über `misc-*` aktiv.

### 9.2 Mini-TU-Fan-out — Nach Optimierung

Gleiche Methode wie Abschnitt 2.3: Mini-TU mit genau einem `#include "<Header>"`, exakte Compile-DB-Flags, `-fsyntax-only -H`, cwd `out`. Rohdaten: `data/fanout_after.csv`, `-H`-Traces `raw/fanout_after_*_H.txt`, generierte Mini-TUs `tiny_after/`. Die Baseline-Werte der zweiten Spalte stammen aus `data/header_fanout.csv` (Baseline-Messung vor Commit `63222df`, Stand `e836f36`); die Werte für `TaskQueue.h` (297) und `Scheduler.h` (310) sind zusätzlich in Abschnitt 2.3 tabelliert.

| Header | Baseline (vor Optimierung) eindeutig geöffnet | Nach Optimierung eindeutig geöffnet | Δ | Nach Optimierung `H_lines_total` | proj. Opens | max. Tiefe |
|---|---:|---:|---:|---:|---:|---:|
| `src/core/config/Config.h` | 280 | 281 | +1 | 359 | 2 | 18 |
| `src/core/config/Service.h` | – (neu) | 217 | neu | 284 | 1 | 15 |
| `src/core/queue/TaskQueue.h` | 297 | 274 | −23 | 355 | 2 | 17 |
| `src/core/scheduler/Scheduler.h` | 310 | 302 | −8 | 393 | 2 | 17 |
| `src/core/storage/Storage.h` | 283 | 260 | −23 | 334 | 3 | 17 |
| `src/core/check/Checker.h` | 282 | 219 | −63 | 286 | 3 | 16 |

Alle Läufe rc=0. **Schlussfolgerung:** `Service.h` öffnet mit **217** deutlich weniger eindeutige Header als `Config.h` (**281**; Differenz 64 ≈ 22,8 %) — die Begründung des Splits ist gemessen belegt. Die vier umgestellten Header verlieren 8–63 eindeutige Header; `Checker.h` profitiert am stärksten (und reduziert die maximale Tiefe von 19 auf 16). `Config.h` selbst steigt um 1 (zusätzlicher direkter Include von `Service.h`) und bleibt damit der zentrale Knoten. Wie in Abschnitt 2.3 sind Mini-TU-Fan-outs obere Schranken.

### 9.3 Präprozessorzeit (`-E -P`) — Nach Optimierung

Gleiche Methode wie Abschnitt 2.3a: drei Läufe pro TU mit exakten Compile-DB-Flags, warmer Cache, `TIMEFORMAT="%R"` (`/usr/bin/time` ist nicht installiert). Erneut gemessen wurde nur `-E -P`; die `-c`- und `-ftime-trace`-Werte in Abschnitt 2.3a sind Baseline und bleiben unverändert.

| TU | Baseline (vor Optimierung) Median (Spanne) s | Nach Optimierung Median (Spanne) s | Δ Median s |
|---|---:|---:|---:|
| WebServer.cpp | 0,274 (0,270–0,276) | 0,274 (0,273–0,283) | 0,000 |
| Config.cpp | 0,345 (0,342–0,355) | 0,340 (0,338–0,341) | −0,005 |
| StatusRenderer.cpp | 0,298 (0,298–0,300) | 0,300 (0,298–0,327) | +0,002 |
| Checker.cpp | 0,282 (0,279–0,290) | 0,265 (0,265–0,269) | −0,017 |

Einzelwerte: `data/timing_after_samples.csv`; Median/Spanne: `data/timing_after.csv`. **Schlussfolgerung:** `Checker.cpp` zeigt disjunkte Spannen (Baseline 0,279–0,290 s, danach 0,265–0,269 s) und einen um rund 6 % niedrigeren Median (0,282 → 0,265 s); `Config.cpp` liegt mit 0,338–0,341 s knapp unter der Baseline-Spanne 0,342–0,355 s (Lücke 0,001 s). `WebServer.cpp` (0,270–0,276 → 0,273–0,283 s) und `StatusRenderer.cpp` (0,298–0,300 → 0,298–0,327 s) überlappen sich mit ihren Baseline-Spannen. Bei nur drei Wall-Clock-Stichproben und ohne Signifikanztest sind diese Unterschiede **nicht robust belegbar**; der Fan-out-Rückgang schlägt sich nicht konsistent in allen vier `-E -P`-Messungen nieder (der Großteil der geöffneten Header ist unverändert STL/System, Abschnitt 2.2). **Es wird keine allgemeine Kompilierzeitverbesserung behauptet.**

### 9.4 `clang-include-cleaner` — Nach Optimierung

Read-only-Lauf ohne `--edit`, pro Compile-DB-Eintrag: `clang-include-cleaner -p /workspaces/pinghq/out --print=changes <TU>` (37 Einträge, alle rc=0). Rohdaten `raw/include_cleaner_after_*.txt`, Zusammenfassung `data/include_cleaner_after.csv`.

| Metrik | Baseline (vor Optimierung) | Nach Optimierung | Δ |
|---|---:|---:|---:|
| Einfügungen | 79 | 98 | +19 |
| Entfernungen | 7 | 10 | +3 |
| TUs mit Entfernungen | 6 | 10 | +4 |
| Einfügungen `"core/config/Config.h"` | 8 | 4 | −4 |

**Zusammensetzung der Entfernungen (Nach Optimierung):** die vier verifizierten Vorschläge aus Abschnitt 2.4 (`<fstream>`, `<utility>`, `<fcntl.h>`, `<unistd.h>` in `WebServer.cpp`, `"core/alert/AlertManager.h"` in `tests/test_alert_detector.cpp`) sind verschwunden, weil sie angewendet wurden. Verbleibend aus der Baseline sind `<unistd.h>` in `tests/test_alert.cpp:24` und `tests/test_engine_alert.cpp:25` (nicht angewendet, bewusst portabel). Neu sind acht Vorschläge, `Config.h` durch `Service.h` zu ersetzen: `MetricsRenderer.cpp:13`, `test_checker_http_tcp.cpp:12`, `test_checker_icmp_custom.cpp:9`, `test_storage.cpp:8`, `test_incident.cpp:11`, `test_taskqueue.cpp:10`, `test_scheduler.cpp:11`, `test_metrics.cpp:8`.

**Einordnung:** der Anstieg der Einfügungen ist eine Folge des Splits — in **23 TUs** wird jetzt `"core/config/Service.h"` vorgeschlagen, weil `Service`/`CheckType`/`ServiceStatus` nicht mehr transitiv aus `Config.h` kommen. Das sind IWYU-Empfehlungen, keine neuen Abhängigkeiten und kein Beleg für toten Code. Gemäß Design wurden **keine** Einfügungsvorschläge automatisch übernommen. Auch die acht neuen Entfernungsvorschläge wurden **nicht** angewendet: sie betreffen keine von Tasks 1–2 berührten Dateien.

### 9.5 `.clang-tidy` — Aktivierung und Findings (dokumentiert, nicht angewendet)

- Aktivierung: `-misc-include-cleaner,` aus `.clang-tidy` entfernt (Commit `6a739a5`); `misc-include-cleaner` läuft jetzt über `misc-*`.
- Lauf: `BUILD_DIR=out ./build-tools/tidy.sh` (hier `BUILD_DIR=out bash build-tools/tidy.sh`, da das Skript nicht ausführbar ist), Exit-Code 0, 16 analysierte TUs. Diagnostik steht in **`tidy_error.log`** (stdout), Statusmeldungen in `tidy.log` (stderr) — die Log-Benennung des Skripts ist bewusst und bleibt unverändert. Die Logs sind user-owned und werden nicht committet; Kopien liegen in `/tmp/opencode/include-analysis/tidy/`.
- **100 Findings:** 99 Einfügungen, 1 Entfernung (`src/core/status/MetricsRenderer.cpp:13`, `Config.h`), 0 Änderungen. 26 davon in von Tasks 1–2 berührten Dateien (ausnahmslos Einfügungen), 74 in anderen Dateien.
- **Keine Source-Änderungen angewendet.** In berührten Dateien gab es keine Entfernungs-/Änderungsvorschläge; Einfügungen würden die Include-Reduktion teilweise rückgängig machen (Design §4). Vollständige Liste mit Datei:Zeile und Symbol: `/tmp/opencode/include-analysis/tidy/findings.md`.
- `tests/test_alert_detector.cpp` wurde von `build-tools/tidy.sh` **nicht** analysiert (das Skript berücksichtigt nur `src/**` und `tests/core_tests/**`, dieses Repo legt Tests direkt unter `tests/`). `build-tools/` ist user-owned und wurde nicht verändert.

### 9.6 Verwendete Befehle (exakt)

```bash
cd /workspaces/pinghq
clang++ --version                    # Debian clang version 22.1.8 (1~deb13u4)
python3 -c "import json;d=json.load(open('out/compile_commands.json'));print(len(d))"  # 37
ninja -C out -n                      # ninja: no work to do.

# Exakte Flags aus out/compile_commands.json (Eintrag src/core/web/WebServer.cpp),
# unverändert von der Baseline (commands.txt):
# /usr/bin/clang++ -DSIMDJSON_DEVELOPMENT_CHECKS -DSIMDJSON_THREADS_ENABLED=1 \
#   -I/workspaces/pinghq/src -I/workspaces/pinghq/out \
#   -isystem /workspaces/pinghq/out/vcpkg_installed/x64-linux/include \
#   -finput-charset=UTF-8 -Wall -Wextra -Wpedantic -Wunused-variable \
#   -Wunused-function -Wunused-but-set-parameter -Wno-unused-parameter \
#   -Wconversion -Wsign-conversion -Wshadow -Wnon-virtual-dtor \
#   -Woverloaded-virtual -Wold-style-cast -Wdeprecated -Wdeprecated-declarations \
#   -Wnull-dereference -Wdouble-promotion -Wformat=2 -Wformat-security \
#   -Wimplicit-fallthrough -fstack-protector-strong -fPIE -Wno-c2y-extensions \
#   -g2 -std=gnu++20 -Werror

# 1) Fan-out (6 Header, Mini-TU, cwd=/workspaces/pinghq/out):
python3 /tmp/opencode/include-analysis/scripts/fanout_after.py
# intern je Header, z. B. Service.h:
printf '#include "/workspaces/pinghq/src/core/config/Service.h"\nint main(){}\n' \
  > /tmp/opencode/include-analysis/tiny_after/src_core_config_Service.cpp
cd /workspaces/pinghq/out
/usr/bin/clang++ Flags wie im Block oben -fsyntax-only -H \
  /tmp/opencode/include-analysis/tiny_after/src_core_config_Service.cpp \
  2>/tmp/opencode/include-analysis/raw/fanout_after_src_core_config_Service_H.txt

# 2) Präprozessorzeit (3 Läufe je TU, cwd=/workspaces/pinghq/out):
python3 /tmp/opencode/include-analysis/scripts/timing_after.py
# intern je Lauf:
TIMEFORMAT="%R"; time /usr/bin/clang++ Flags wie im Block oben -E -P \
  /workspaces/pinghq/src/core/check/Checker.cpp >/dev/null

# 3) clang-include-cleaner (read-only):
python3 /tmp/opencode/include-analysis/scripts/include_cleaner_after.py
# äquivalent je TU:
/usr/lib/llvm-22/bin/clang-include-cleaner -p /workspaces/pinghq/out \
  --print=changes /workspaces/pinghq/src/core/web/WebServer.cpp

# 4) clang-tidy (Task 3; Findings hier nur dokumentiert):
BUILD_DIR=out bash build-tools/tidy.sh
```

Die Skripte liegen in `/tmp/opencode/include-analysis/scripts/` und lesen die Flags zur Laufzeit aus `out/compile_commands.json`. Die vollständige Baseline-Befehlsliste steht in `/tmp/opencode/include-analysis/commands.txt`.

### 9.7 Gesamtbewertung

Der Header-Split ist im Fan-out messbar erfolgreich (`Service.h` 217 vs. `Config.h` 281; `Checker.h` 282 → 219). Die `-E -P`-Zeiten zeigen kein einheitliches Bild: `Checker.cpp` (Median rund 6 % niedriger) und `Config.cpp` (minimal niedriger) haben disjunkte Spannen, `WebServer.cpp`/`StatusRenderer.cpp` überlappende; bei n=3 ist der Unterschied nicht robust belegbar. `misc-include-cleaner` ist aktiv und liefert zusätzliche, dokumentierte Hinweise; der Anstieg der Einfügungsvorschläge geht überwiegend auf den nun nötigen direkten `Service.h`-Include zurück. Die aktualisierte Empfehlung steht in Abschnitt 7: keine globale cpplint-Änderung, keine automatischen IWYU-Einfügungen, Pimpl für `MonitorEngine.h`/`WebServer.h` bleibt offenes Follow-up.
