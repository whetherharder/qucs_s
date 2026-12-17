# W-O — дерево проекта + именованные графики в каноническом JSON (экспорт/импорт)

**Дата:** 17.12.2026. **Режим:** реализация (core + fork) по директиве пользователя: «дерево проекта делаем вместе с именованными графиками; это должно работать при импорте/экспорте; .dat под графики пока ок для простоты».
**VM altawr-win-dev:** заморожена — не поднималась, вся работа локально (сборки в docker-образе сертифицированного гейта).

**Ветки:**
- core: **whetherharder/altawr#103** — `nb/wo-tree-named-graphs` (база origin/main c02953c);
- fork: **whetherharder/qucs_s#32** — `nb/wo-tree-named-graphs` (база origin/altawr/base 45ad2a8d);
- manifest: отдельная ветка core по дом-паттерну (секции history_db/multi_sp_analyses входят отдельным manifest-PR после фичевого PR; скрипт вставки — один python-проход перед закрывающей скобкой, остальной файл байт-в-байт).

---

## Раздел 1. Схема: аддитивный top-level член `"project"` канонического JSON

Расширение проходит через ядро (владелец контракта) по прецеденту multi-.SP (#96): **аддитивный опциональный член, строгий парс, writer пишет только когда схема несёт дерево** — все прежние файлы байт-стабильны.

```json
{"type":"schematic", "circuit":{...}, "analysis":{...}, "presentation":{...},
 "project":{                                  // опционально; пишется только при наличии
  "type":"project","name":"myproj",
  "schematics":[{"type":"project_item","name":"lpf","file":"lpf.sch"},...],
  "datasets":  [{"type":"project_item","name":"lpf","file":"lpf.dat"},...],
  "graphs":    [{"type":"named_graph","name":"lpf_graphs#1",
                 "graph_type":"rectangular",   // см. таблицу типов ниже
                 "dataset":"lpf",              // датасет окна графика, ПО ИМЕНИ
                 "axes":[{"type":"graph_axis","name":"y","log":true,"auto":false,
                          "minimum":-20,"maximum":0,"step":5,"label":"dB(S21)"}],
                 "traces":[{"type":"graph_trace","expression":"S[2,1]",
                            "dataset":"lpf_opt"}]}]}}
```

Ключевые семантические решения:

1. **Данные графиков остаются в .dat** — канонический JSON не несёт ни одной точки данных. Графики ссылаются на датасеты **по имени** (`project_item.name`), трасса — `{"expression","dataset"}`; на стороне форка это отображается в родной механизм qucs `Graph::Var = "выражение:датасет"` (`diagrams/diagram.cpp:945`, `Graph::loadDatFile` резолвит `<путь>/<датасет>.dat`). Это ровно AWR-семантика «график привязан к Data Set».
2. **`graph_type`** — словарь один-к-одному с классами диаграмм форка и типами AWR из W-D: rectangular=Rect (AWR Rectangular), smith=Smith (Smith Chart Z), admittance_smith=ySmith (Smith Y), polar=Polar (Polar Grid), ps/sp=PS/SP, tabular=Tab (Tabular), rect3d=Rect3D (3D Graph), locus=Curve (аналог Constellation), timing=Time, truth=Truth.
3. **Оси** — AWR-паритетная поверхность конфигурации: `log/auto/minimum/maximum/step/label`. Имена осей валидируются по типу: rectangular — x/y/y2 (левая/правая), rect3d — x/y/z, сеточные типы (smith/polar/ps/sp/tab/…) осей не несут. `auto=false` требует конечных minimum<maximum и step>0 (инвариант ручных пределов qucs).
4. **Валидация ссылок** (дом-дисциплина портов→узлов): уникальность имён внутри каждой коллекции; `graph.dataset` и `trace.dataset` обязаны разрешаться в `datasets` — иначе named fail-fast (invalid_connectivity). Экспорт синтезирует недостающие записи `<имя>.dat`, чтобы график мог существовать до первой симуляции (модель AWR: график создаётся раньше данных).
5. **Именование графиков** — конвенция форка `<базовое-имя-dpl>#<порядковый>`: имя кодирует страницу-носитель (граф = окно ⇒ в qucs окно = страница Data Display), поэтому восстановление регруппирует по префиксу `#` и повторный экспорт синтезирует те же имена (round-trip стабилен). Имена объектов-файлов — `completeBaseName`.
6. **`project.name`** — имя директории проекта без суффикса `_prj`; для схемы вне проекта — имя директории.
7. **Оптимизатор проходит дерево насквозь бесплатно**: e2e `patchPatchedCanonical` копирует загруженную `Schematic` в памяти и переписывает `canonical(Schematic)` — пропатченный canonical сохраняет член `project` (проверено тестом: байт-стабильный re-write через core writer).

## Раздел 2. Что сериализуется (Export)

`File -> Export AltAWR canonical JSON...` (форк): `altawrBridgeExportCanonicalJson` теперь после импорта схемы и ре-аттача Opt-метаданных **коллектирует дерево проекта** (`altawrCollectProject`) и заполняет `schematic.project` перед `canonical(schematic)`:

- **schematics** — отсортированные `*.sch` директории схемы (имя = completeBaseName, file = имя файла);
- **datasets** — отсортированные `*.dat` + синтез записей, на которые ссылаются графики, но которых ещё нет на диске (файл `<name>.dat`);
- **graphs** — из **каждой** `*.dpl` страницы Data Display директории (парсер форка шаред-формата `Diagram::save`: тип-токен, поля осей на фиксированных позициях сохранения, записи `\t<"Var" ...>`); не-моделируемые атрибуты (позиция, перья, маркеры, повороты) игнорируются — модель несёт AWR-паритетную поверхность (тип/оси/трассы), не пиксельную геометрию.

Диаграммы на канве самой схемы НЕ входят в дерево как графики — они презентация (уже переносятся вербатимом в `presentation.diagrams`); «именованные графики» = страницы Data Display (окна вне схемы) — это и есть AWR-подобные окна графиков.

## Раздел 3. Импорт: восстановление дерева и графиков

`File -> Import AltAWR canonical JSON (patched)...` дополнен (поток применения значений не изменился; для legacy-файлов без члена — поведение прежнее):

1. парс члена `project` (`altawrParseCanonicalProject`, строгие поля с именованными путями, толерантен к отсутствию);
2. **восстановление окон графиков**: `altawrBuildDisplayTexts` строит по одной странице Data Display на префикс `#`, каждая трасса получает Var `выражение:датасет`; страницы пишутся рядом со схемой и открываются табами (`slotChangePage`) — окна графиков привязаны к датасетам родным загрузчиком qucs (данные подхватятся из `<датасет>.dat` при наличии);
3. **дерево проекта**: новый док `AltAWR Project` (левая зона, как Main Dock) — секции **Schematics / Datasets / Graphs**, у строки графика — тип и датасет; активация строки (двойной клик/Enter) открывает страницу графика; док заполняется и на экспорте (читается записанный член), и на импорте.

Скриншот-описание (GUI после импорта): слева — док «AltAWR Project» с тремя секциями; секция Graphs содержит строки `lpf_graphs#1 (rectangular, lpf)` и `lpf_graphs#2 (smith, lpf)`; в таб-зоне открыта страница `lpf_graphs.dpl` с двумя диаграммами — прямоугольной (log-ось Y с ручными пределами −20…0, шаг 5) и Smith; трассы подписаны легендой, данные читаются из `lpf.dat`/`lpf_opt.dat`.

## Раздел 4. Round-trip доказательство

**Уровень fork (altawr_bridge_test, headless ctest):** сценарий `runProjectTreeScenarios` на сертифицированном фикстуре `lpf_lumped_ideal.sch`:
- `myproj_prj/{lpf.sch, lpf.dat, lpf_opt.dat, lpf_graphs.dpl(2 графика: Rect с ручной log-осью Y и двумя трассами — вторая на датасет lpf_opt по имени; Smith)}` → export → член присутствует; парсер форка сверяет дерево (имена, файлы, синтез lpf_graphs-датасета);
- **ядро-контракт**: `parseCanonicalSchematic` принимает форк-экспорт, `canonical()` переписывает его **байт-в-байт**;
- **импорт→ре-экспорт**: `altawrBuildDisplayTexts` восстанавливает страницу → свежая директория `round_prj` → повторный экспорт → семантическое равенство: имя проекта, schematics, datasets (порядок и содержимое), оба графика — имя/тип/датасет/оси (log/auto/min/max/step/label)/трассы (выражение+датасет) — всё совпадает;
- fail-fast: неизвестный `graph_type` (именованная ошибка), legacy-файл без члена → present=false.

**Уровень core (canonical_json_importer_tests):** typed round-trip члена (равенство структур + байт-стабильный re-write + rect3d с ручной осью z) и suite named fail-fast (неизвестный тип, висячие ссылки на датасет (граф и трасса), дубликаты имён, имена осей по типу, диапазоны ручных осей, неизвестные поля, отсутствие члена = legacy).

**Оптимизационная петля:** член `project` переживает патч оптимизатора (копия Schematic в памяти) — дерево и графики не теряются при «экспорт → прогон → пропатченный canonical → импорт».

## Раздел 5. Гейт

- **core:** `tools/verify_local.sh --full` — PASS по всем трём конфигурациям (release-optimization / core-release / asan-ubsan), **0 новых предупреждений** против origin/main (c02953c): release **37/37**, core **32/32**, asan **37/37** (лог `gate-core-verify.log`; билд блокировкой /tmp/altawr-build.lock — параллельная волна честно ждала очереди).
- **fork:** docker-гейт сертифицированным рецептом (образ deps-pagmo, core = голова altawr#103, JOBS=3): **FORK_BUILD_OK + ctest 7/7** (bridge / opt-e2e / runopt / export / qtcharts / diagram-marker / Geometry), `altawr_bridge_test` — **OK, 364 проверки**, включая все сценарии проекта (лог `fork-gate.log`, скрипт `fork-wo-build.sh`).
- **Находка гейта (не от W-O):** ветка форка altawr/base ни разу не гонялась против ядра с W-L — `altawr_opt_e2e_test` форка перечисляет исходники ядра явно и не знал про history-db (undefined RunWriter); закрыто в этом же PR: history+sqlite амальгама встроены в bridge-библиотеку (те же источники, что и leaf altawr_history ядра; sqlite3.c без варнингового набора, SQLITE_ENABLE_API_ARMOR=0).

## Раздел 6. Границы и осознанные упрощения (для честности)

- Графики-объекты пока без реального пользовательского имени: имена синтезируются конвенцией `<страница>#<n>` (переименование/дублирование графиков — следующий slice; для постоянных имён нужно персистентное имя в DIAMarker — fork-расширение формата).
- Стилизация трасс (цвет/толщина/стиль) в канонический член не входит — восстанавливается дефолтами; оси и привязки данных — входят.
- Дерево док — read-only просмотр; speed-menus (Add/Rename/Delete объектов) — следующий slice (W-M §1.3 1.7).
- `altawrBuildDisplayTexts` пишет страницы с дефолтной геометрией (0,0,600,400) — координаты канвы не часть контракта.
- Версия в шапке генерируемых .dpl — литерал 26.1.1 (qucs принимает older-version файлы молча; переконфигурация не требуется).

## Приложение: файлы

- core (nb/wo-tree-named-graphs): `src/core/circuit.hpp/.cpp` (типы ProjectTree/NamedGraph/GraphAxis/GraphTrace/ProjectItem, GraphType, canonical()+validate()), `src/core/canonical_json_importer.hpp/.cpp` (строгий парс члена + схема-док), `tests/core/canonical_json_importer_tests.cpp` (+2 теста, 16/16).
- fork (nb/wo-tree-named-graphs): `qucs/qucs-altawr-project.{hpp,cpp}` (модель+парсер+билдер+коллектор), `qucs/qucs-altawr-projecttree.{hpp,cpp}` (док), `qucs/qucs-altawr-bridge.cpp` (экспорт заполняет дерево), `qucs/qucs.{h,cpp}` (док + восстановление страниц + расширение действий), `CMakeLists.txt`, `test/altawr/altawr_bridge_test.cpp` (сценарий проекта).
- manifest: `vendor/optimization-manifest.json` — секция `project_tree_named_graphs` (единая python-вставка, `tools/`-скрипт воспроизводит; отдельный manifest-PR по паттерну #101/#102).
- Гейт-логи: `results/wave-wo-20261217/gate-core-verify.log`, `results/wave-wo-20261217/gate-fork.log`.
