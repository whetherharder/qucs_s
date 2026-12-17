# Cycle-B: altawr core как сабмодуль форка + правда о паре (fork main x core ed6816f) (2026-12-17)

**Дата:** 17.12.2026. **Режим:** реализация (форк) по директиве пользователя: «все используемые форки должны быть сабмодулями подключены и если в форк изменения требуются в мастере должен обновляться актуальный комит всех сабмодулей».
**Ветка:** `nb/core-submodule` (база origin/altawr/base `775a1953` — слияние PR #33; правки не пересекаются с qucs.cpp).
**VM altawr-win-dev:** не поднималась — вся работа локальная (docker-гейт на ноутбуке); состояние — заморожена (не менялось).

---

## 1. «До» — точный вердикт воспроизведения (CYCLE-B BLOCKED до фикса)

Пара «форк `origin/altawr/base bdc0b19b` + ядро ровно `origin/main ed6816f`» **не проходит configure**. Воспроизведено сертифицированным рецептом гейта (свежие чекауты обоих, docker deps-pagmo, warm ccache), лог `glue-repro.log`:

```
CMake Error at CMakeLists.txt:137 (file):
  file SHA256 failed to read file
  "/altawr/vendor/source/cpp-peglib/peglib.h": No such file or directory

CMake Error at CMakeLists.txt:140 (message):
  Vendored cpp-peglib peglib.h sha256 mismatch: (pinned Release v1.31.0, commit 8bf60e6df2659fe8a6c39f338f559a6f30493d46)
-- Configuring incomplete, errors occurred!
```

**Причина:** глю моста форка была безусловной по эре ядра: жёсткая sha256-проверка `vendor/source/cpp-peglib/peglib.h` и встраивание `src/core/awr_expr.peg`. Волна ядра W-N (commit `09f6917`, вошёл в main до `ed6816f`) перевела evaluator на muParserX и УДАЛИЛА оба файла — конфигурация против любого main-после-W-N умирала. Никакого «устаревшего чекаута» в исходном утверждении не было: pair genuinely не конфигурируется.

## 2. «После» — глю форка, поддерживающий обе эры

`CMakeLists.txt` (только глю, без правок C++ форка):

- **era-детект**: есть `src/core/awr_expr.peg` → peglib-эра (прошлый путь байт-в-байт: sha256-пин `27f9d4fd…` + configure-time встраивание грамматики); есть `vendor/source/muparserx/parser/mpParser.cpp` → muParserX-эра; нет ни того ни другого → именованный FATAL.
- **muParserX-эра**: ровно те же 38 источников `parser/*.cpp`, что компилирует собственный таргет `altawr_muparserx` ядра, в warning-изолированном статическом `altawr_fork_muparserx` (та же include-директория, cxx_std_17, scoped `-Wno-unused-parameter`), линкуется PRIVATE в мост — зеркально тому, как ядро линкует его PRIVATE в `altawr_core`. Публичный `expression.hpp` в обеих эрах свободен от движка; peglib-SYSTEM-include стал условным.
- **Правки C++ форка не понадобились**: единственный публичный заголовок ядра, который включает мост и который различается между эрами, — `src/tools/e2e_core.hpp`, различие чисто аддитивное (та самая W-P-поверхность `pagmo_de/pagmo_pso_gen/pagmo_population`, которую мост форка уже потребляет; в main `ed6816f` она входит через PR #106).

## 3. Сабмодульная привязка (директива)

- **`altawr-core` сабмодуль**: URL `git@github.com:whetherharder/altawr.git`, пин **`ed6816fd19e32694abd9c544bb753e4cb443a7b0`** (ровно origin/main, фикс #107). URL — тот же ssh-remote, через который VM уже пушит оба репозитория (проверено локально: `git ls-remote` резолвится; на хосте без ключа — правка URL checkout'а или `url.*.insteadOf`, пин не меняется; документировано в README §2).
- **CMake**: пустой `ALTAWR_CORE_DIR` по умолчанию = чекаут сабмодуля (`${CMAKE_CURRENT_SOURCE_DIR}/altawr-core`); свежий клон без `git submodule update --init` собирается «как upstream» с именованным notice; явный непустой `ALTAWR_CORE_DIR` по-прежнему выигрывает (сертифицированные path-based гейты не ломаются).
- **`contrib/AltAWR-MSI/build-msi.ps1`**: `-AltawrCore` по умолчанию = `<fork>\altawr-core`; явный параметр выигрывает. Сборка worker'а (`-S $AltawrCore`) идёт в чекаут сабмодуля.
- **README §2/§6**: правило «изменение, требующее другой коммит ядра, двигает указатель сабмодуля в ТОМ ЖЕ PR — пин путешествует вместе с кодом, который его требует»; шаги `--recurse-submodules` / `submodule update --init`; `git submodule status` — в evidence.

## 4. Гейты (docker, сертифицированный рецепт, JOBS=3, тёплый ccache `~/.cache/altawr-ccache-docker`)

1. **Gate A** — глю-фикс против ЛИТЕРАЛЬНОГО ядра `ed6816f` (fork `nb/core-glue-ed6816f`@`ec1efcf4`, mount-привязка): **CONFIGURE_OK + ctest 7/7 + FORK_BUILD_OK**, 0 предупреждений (лог `glue-gate-a.log`). Это компиляционный вердикт tips-pair по коду форка.
2. **Gate C — финальный вердикт цикла B**: ветка `nb/core-submodule`, сабмодуль на `ed6816f`, сборка через привязку ПО УМОЛЧАНИЮ — без `/altawr`-mount, без `-DALTAWR_CORE_DIR`; configure-лог подтверждает «bridge: enabled (core: /work/qucs_s/altawr-core)». Результат — см. §5 (лог `core-submodule-gate.log`).
3. Примечание к рецепту Gate C: из копии дерева сборки исключён только `altawr-core/results` (524M core-evidence-истории, не вход сборки; src/vendor/tests/CMakeLists копируются целиком), tmpfs `/work` поднят до 2GiB.

## 5. Вердикт

**CYCLE-B SAFE.**

Gate C (ветка `nb/core-submodule`, сабмодуль `altawr-core` @ **ed6816f**, сборка через привязку ПО УМОЛЧАНИЮ — без `/altawr`-mount и без `-DALTAWR_CORE_DIR`; configure-лог: «AltAWR canonical JSON bridge: enabled (core: /work/qucs_s/altawr-core)»):

- **CONFIGURE_OK** → **ctest 100%: 7/7** (bridge / opt-e2e / runopt / export / qtcharts / diagram-marker / Geometry), 0 упавших;
- **`altawr_runopt_test`: OK — 931 проверки** (включая Luksan e2e-прогоны LD_LBFGS/LD_VAR1/LD_VAR2 с гейтами правды завершения из PR #33 — теперь на ядре с фиксом #107; happy path round-trip без изменений);
- **FORK_BUILD_OK** (1424 цели — +39 muparserx TU; единственные предупреждения — прежние bison/flex-предупреждения qucsator_rf, к глю отношения не имеют);
- worker/MSI-путь (`-S <fork>\altawr-core`) покрыт дефолтом в `build-msi.ps1`; сам MSI-цикл на VM использует тот же сабмодульный чекаут.

Пара tips (fork main после #33 + ядро main ed6816f) конфигурируется, собирается и проходит тесты. Раньше (до этой ветки) она падала на configure — воспроизведение и точный текст в §1.

## 6. Файлы

- `CMakeLists.txt` — era-глю + дефолт `ALTAWR_CORE_DIR` на сабмодуль.
- `.gitmodules`, gitlink `altawr-core` @ ed6816f.
- `contrib/AltAWR-MSI/build-msi.ps1`, `contrib/AltAWR-MSI/README.md` — дефолт и правило того же PR.
- `results/core-submodule-20261217/` — этот отчёт, `gate-core-submodule.sh`, `core-submodule-gate.log`, `glue-repro.log`, `glue-gate-a.log`.

**PR:** `nb/core-submodule` → `whetherharder/qucs_s` base `altawr/base`. PR #33 (truth gates) не тронут; ветка-сателлит `nb/core-glue-ed6816f` не выпускается отдельным PR — её коммит входит в эту ветку (cherry-pick).
