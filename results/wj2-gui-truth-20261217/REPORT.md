# W-J2 GUI: правда о завершении оптимизации в диалоге Run (`altawrFinishRun`) (2026-12-17)

**Дата:** 17.12.2026. **Режим:** реализация (форк) по срезу W-J2-GUI. Отчёт о reopen-чеке W-J2 — `results/nlopt-scaled-domain-20261217/REPORT.md` (core, ветка `vm/nlopt-scaled-domain`, разделы 1.3 и 3): GUI показывал ВСЁ, кроме `cancelled`, как «Optimization finished … Applied K of M», включая прогон с `Termination: library_error` (NLopt result code −1) и результатом-углом.

**VM altawr-win-dev:** не поднималась — вся работа локальная (docker-гейт на ноутбуке); по завершении задачи состояние — заморожена (не менялось).

**Ветка форка:** `nb/wj2-gui-termination-truth` (база origin/altawr/base `bdc0b19b`).
**Коммит:** 18c2beee — гейт правды в `qucs/qucs.cpp` (`altawrFinishRun`) + проверки причин завершения в headless-тесте `runLuksanRuns`; второй коммит — evidence (этот отчёт, лог гейта, скрипт).

---

## 1. Что изменено

### 1.1 `qucs/qucs.cpp` — `altawrFinishRun` (общий хвост Run и Continue)

Классификация исхода строится по самому отчёту (поля `AltawrRunoptReport`, зеркалирующие `E2eSummary` ядра: `termination`, `terminationDetail`, `initialCost`, `bestCost`) — те же поля, на которые ядро в `altawr#107` поставило e2e-гейты (`summary.best_cost <= summary.initial_cost`, `summary.termination != "library_error"`):

- **failure** = `termination == "library_error"` (библиотека оптимизатора не смогла; адаптер отображает любой нераспознанный код NLopt, например Luksan `NLOPT_FAILURE` несмасштабированного SI-домена, в `library_error`) **или** `bestCost > initialCost` (лучший найденный пункт хуже старта — прогон так и не улучшил номиналы).
- failure → сообщение об ошибке (см. ниже), **план импорта-назад НЕ применяется** (`applied = 0`; схема остаётся ровно в исходном состоянии), в Details блок значений помечается «Import-back plan (NOT applied):».
- прочие завершения (`cancelled` / `budget_exhausted` / `library_converged` / `grid_exhausted` / `target_reached` / `stagnation` / `timed_out`) → прежние тексты и прежнее применение, байт-в-байт (round-trip сохранён).

Сообщение о провале: заголовок «Optimization FAILED after N evaluation(s): …» с кодом терминации (`termination: library_error`) или сравнением цен (best > start), строкой «Termination detail: …» когда она есть, и явным «Nothing was applied to the schematic; the document is unchanged.» Стилистика — стандартная ошибочная этой кодовой базы: иконка `QMessageBox::Critical` (весь остальной GUI сообщает об ошибках через `QMessageBox::critical`). Детали (Engine/Algorithm/Termination/Cost/Evaluations/цели) показываются как раньше — диагностика не теряется.

Решения (документированные, вне букв текста задачи):

1. **Семантика чекпойнта не тронута**: `cancelled`/`budget_exhausted` по-прежнему пишут/обновляют чекпойнт независимо от гейта правды (прогон с budget-провалом сохраняет точку возобновления; провал меняет только отчёт и применение). Ветка «завершённые» по-прежнему снимает чекпойнт.
2. **Хранилище результатов и окно результатов не тронуты**: `altawrStoreRunResults` и `live->showFinalResults()`/`altawrShowResultDialog()` выполняются и на провале — трасса/кривые остаются доступны для диагностики; заголовок об ошибке — главный носитель правды.
3. Сравнение цен — строгое `>`, без epsilon, ровно как гейты ядра `altawr#107` (проверки `CHECK(summary.best_cost <= summary.initial_cost)` в `tests/tools/e2e_lpf_tests.cpp`). NaN из-за такого сравнения провалом не считается (совпадает с семантикой ядра).
4. Отдельные случаи не разветвляются: `library_error` + worse-than-start одновременно — один провал, причина называется библиотечная (обе строки есть в Details).

### 1.2 `test/altawr/altawr_runopt_test.cpp` — `runLuksanRuns` (NLopt-сборки)

К каждому из трёх реальных e2e-прогонов (LD_LBFGS/LD_VAR1/LD_VAR2, LPF-фикстура, 30 evaluations) добавлены проверки причины завершения — error-завершение не считается успехом:

- `report.termination != "library_error"` (в сообщении — фактический termination и detail);
- `report.bestCost <= report.initialCost` (лучший пункт не хуже старта).

То же зеркало гейтов ядра `altawr#107`; комментарий в тесте ссылается на reopen-чек W-J2.

## 2. Round-trip (не сломать нормальные завершения)

Тексты и поведение «Optimization finished …» / «Optimization stopped …» и применения плана не менялись: обе прежние ветки заголовка сохранены дословно, `altawrApplyPlan` вызывается при `!failed` как раньше, иконка `Information` и `Ok`-кнопка прежние. Гейт правды добавляет только новую третью ветку (failure) и условие неприменения. Существующие тесты round-trip (`runHappyPath`, `runBudgetTerminated`, `runStopMidwayCheckpointResume`, reopen-семантика) проходят без изменений (см. §4).

## 3. Гейт

- Локальный docker-гейт сертифицированным рецептом (образ deps-pagmo, JOBS=3, тёплый кэш `~/.cache/altawr-ccache-docker`), скрипт `fork-wj2-gui-truth-build.sh`, лог `fork-gate.log`.
- **Отклонение от буквы задачи (решение вместо вопроса):** буквальный «core origin/main ed6816f» форк на базе `bdc0b19b` не конфигурирует: `ed6816f` несёт W-N (evaluator переписан на muParserX, `src/core/awr_expr.peg` и `vendor/source/cpp-peglib` удалены), а CMakeLists форка требует peglib-эру (жёсткий FATAL на отсутствующем `awr_expr.peg`, sha256-пин `27f9d4fd…`, компиляция peglib-era `src/core/expression.cpp`), плюс `src/optimizer/parallel_executor.cpp` и `E2eConfig::pagmo_population` (W-P) и `ProjectTree` в `src/core/circuit.hpp` (W-O). Единого такого коммита в main-линии нет (W-O-ядро `7d8020f` без W-P-поверхности e2e, W-P-ядро `9fb58e7` без W-O-кода, `118900e`/`ed6816f` уже в muParserX-эру). Поэтому гейт-ядро собрано как `vm/wj2-gui-gate-core` = `7d8020f` (голова core PR altawr#103 W-O — ровно то ядро, что сертифицированный W-O fork-гейт потреблял) **+ вишнепики**: три коммита `altawr#107` (`d1327da` масштабированный домен NLopt, `641d21c` регрессионные тесты и e2e-гейты, `41150cb` портируемость теста) и W-P e2e-поверхность `89c4813` (`pagmo_population`/registry 16 — коммит, уже сертифицированный в линии core PR altawr#106). Все вишнепики применились без конфликтов; manifest JSON валиден, все пины (peglib sha256, parallel_executor, ProjectTree, pagmo_population, `library_error`-гейты e2e) проверены. Смысл требования задачи — «ядро с фиксом #107, чтобы тесты форка его использовали» — выполнен: Luksan-прогоны в гейте идут на ядре с зафиксированным #107 (голова `d1af1b2`).

## 4. Числа гейта

Локальный docker-гейт (`fork-wj2-gui-truth-build.sh`, лог `fork-gate.log`, JOBS=3, тёплый кэш `~/.cache/altawr-ccache-docker`, образ `altawr-qucs-s-linux-deps:26.1.1-ccache-git-pagmo`):

- форк: ветка `nb/wj2-gui-termination-truth`, голова `18c2beee` (на момент запуска гейта);
- гейт-ядро: `vm/wj2-gui-gate-core`, голова `d1af1b2` (см. §3);
- **FORK_BUILD_OK** (сборка 1385 целей + install + `qucs-s` на месте; предупреждений в `qucs/qucs.cpp` и `test/altawr/altawr_runopt_test.cpp` нет);
- **ctest: 100% — 7/7** (altawr_bridge_test, altawr_opt_e2e_test, altawr_runopt_test, altawr_export_test, altawr_qtcharts_test, altawr_diagram_marker_test, GeometryTest), общее время 1.11 s;
- **`altawr_runopt_test`: OK — 931 проверки**, включая `runLuksanRuns`: реальные e2e-прогоны `nlopt_LD_LBFGS` / `nlopt_LD_VAR1` / `nlopt_LD_VAR2` на LPF-фикстуре (30 evaluations каждый) — у каждого `termination != "library_error"` и `bestCost <= initialCost` (6 новых проверок правды завершения; остальные 925 — прежние сценарии, включая round-trip нормальных завершений: happy path `grid_exhausted` c применением плана, `budget_exhausted`, stop-midway + checkpoint + warm-started continuation, reopen-семантика);
- контрольный прогон verbose: happy path «evaluations=5, cost 0.55588 -> 0.532593, termination=grid_exhausted, changes=2» — прежнее поведение завершений не изменилось (см. §2).

## 5. Файлы

- `qucs/qucs.cpp` — `altawrFinishRun`: гейт правды, неприменение плана при провале, критическая стилистика, ветка заголовка провала; комментарии.
- `test/altawr/altawr_runopt_test.cpp` — `runLuksanRuns`: +2 проверки на алгоритм (termination != library_error, bestCost <= initialCost).
- `results/wj2-gui-truth-20261217/` — этот отчёт, `fork-wj2-gui-truth-build.sh`, `fork-gate.log`.
