# Подключение базы к игре

База — заготовка: при каждой сборке её Java-исходники копируются в **собственный пакет игры**
(`<пакет приложения>.launcher`, например `org.ut3.port.launcher`), а всё, что отличает игры без логики,
описывается в `android/port.json`. Пример полного подключения — Unreal Tournament 3 (§7).

## 1. Подмодуль

```powershell
git submodule add https://github.com/<owner>/<launcher-repo>.git android/launcher
git submodule update --init
```

Сборка игры ищет базу так: переменная `PORT_LAUNCHER` → `android/launcher` (подмодуль) → соседняя папка
`../launcher` (удобно, пока репозиторий базы не опубликован или игра ещё не в git, как ut3 сейчас).

## 2. `android/port.json`

Проверка: `python android/launcher/tools/launcher.py check --spec android/port.json`.

| Поле | Значение |
|---|---|
| `schema` | `1` |
| `app.label` | имя приложения (уведомления, плашки) |
| `app.title`, `app.subtitle` | шапка лаунчера; текст или `{"en": …, "ru": …, "de": …, "pl": …}` |
| `app.javaPackage` | пакет базы; по умолчанию `<package из манифеста>.launcher` |
| `app.performanceHud` | `true` добавляет настройку оверлея производительности, если порт передаёт интервалы кадров |
| `app.logTag` | тег logcat игры (справочно) |
| `app.storage` | папка порта в общей памяти: `{storage}` = `/sdcard/<storage>` |
| `folders[]` | дополнительные карточки папок, например модов: `path` внутри `{storage}/`, `{files}/` или `{private}/`, `title`, необязательный `hint`. Создание идёт в фоне. Карточки видны вместе с игровыми настройками после обнаружения файлов. |
| `app.github` | `owner/repo`; пусто — без ссылки на GitHub и без проверки обновлений |
| `app.updates` | `false` — не проверять обновления даже при заданном `github` |
| `app.languages` | подмножество `en`, `ru`, `de`, `pl` для выбора языка |
| `app.hooks` | класс игры, реализующий `PortHooks` (необязательно) |
| `app.allFilesAccess` | игра читает файлы по путям вне папок приложения → «Доступ ко всем файлам» (по умолчанию `true`) |
| `app.localNetwork` | LAN-игра → разрешение `ACCESS_LOCAL_NETWORK` (Android 17), спрашивается перед первым запуском |
| `app.autoLaunch` | значок сразу запускает последнюю игру, если её прошлый старт этой сборки дошёл до первого кадра |
| `app.gameModeNotice` | Game-mode tip before the start on HyperOS, One UI, realme UI / ColorOS / OxygenOS, vivo and HONOR (see "Game-mode tip" below); `true` or `false` only, default `true`. The older `app.hyperosNotice` is still accepted and no longer decides anything |
| `app.processes.launcher` | процесс лаунчера (по умолчанию `:launcher`; игра остаётся в своём) |
| `app.licenses` | файлы ассетов и папки (с `/` на конце) для экрана «Лицензии»: строка или `{"path": …, "title": …}` (понятное имя вместо имени файла); `licenses/` добавляется всегда |
| `app.mountSidecarLimitMB` | сколько сжатых файлов архива допустимо распаковать рядом при игре из архива (256) |
| `theme.*` | `background` (массив цветов градиента), `card`, `cardStroke`, `cell`, `accent`, `accentDark`, `primaryFill`, `playGlow`, `playParticles`, `text`, `muted`, `error`, `good`, `titleFont` (`sans-serif-medium`, `serif-bold`, …); эффект запуска — [PLAY_BUTTON.md](PLAY_BUTTON.md) |
| `distributions[]` | дистрибутивы игры (см. ниже) |
| `renderers.failureWindowSeconds` | how long after the first presented frame a GPU device loss still counts as the renderer's failure (see "Renderer failure"); integer 0–600, default 30 |
| `renderers` | `default`, `modes[]`: `id`, `kind` (`gles`/`vulkan`/`turnip`), `title`, `description`, `vulkan` (`"1.3"`), `minSdk`, `adreno` (`[600, 799]`), `libraries` (что должно лежать в `nativeLibraryDir`), `driver` (для `turnip` обязательно: библиотека драйвера, которую проба грузит через adrenotools), `needsBC` (игре нужны BC1–3; без них режим недоступен; по умолчанию `true`, у `"probe": "version"` — `false`), `probe` (только для `kind: vulkan`, что проверяет проба драйвера: `"dxvk"` — по умолчанию, требования DXVK: Vulkan 1.3, robustness2, его возможности, BC1–3; `"version"` — собственный Vulkan-рендерер порта: достаточно, чтобы драйвер загрузился в `:probe` и давал версию не ниже `vulkan` (поле обязательно), BC1–3 — только при явном `"needsBC": true`, сконвертированные текстуры режим не закрывают), `option` (ключ bool-опции из `options`: пока она выключена, режим недоступен, а в его карточке написано, какую опцию включить; так собственный рендерер порта ставится «за галку», Heroes V 2026-11-20) |
| `options[]` | `key`, `type` (`bool`/`choice`/`text`), `default`, `title`, `hint`, `only` (id дистрибутивов), `choices` (`value`, `title`), `defaultMinRamGiB` (порог ОЗУ для включения bool по умолчанию), `arm64Only` (скрыть и выключить в 32-битном процессе), `offer` (у bool: вопрос — текст или `{"en": …, "ru": …}` — который «Играть» задаёт один раз, пока опция выключена и игрок её не трогал: «Включить» сохраняет её включённой, «Не сейчас» оставляет выключенной, оба ответа запускают игру; отмеченный ответ — `offered.<key>` в выборе игрока) |
| `cleanup.categories[]` | `id`, `part`, `title`, `hint`, `globs` (`*`, `?`, `**`; `папка/` — папка целиком; без учёта регистра) |
| `textures.backend` | класс игры, реализующий `TextureBackend` для конвертации и удаления кэша. Можно задать только известные форматы без конвертера |
| `hints.gameFiles` | подсказка в карточке «Файлы игры» |
| `hints.options` | подсказка внизу карточки опций (например, где настройки самой игры) |

Отчёт пробы (`files/launcher/probe.txt`) один на все режимы: в нём то, что драйвер даёт (`stock.api`, `stock.bc`), и
вердикт DXVK (`stock.status`, `stock.missing`). Режим с `"probe": "version"` сверяет загрузку драйвера,
версию, `maintenance1` и перечисленные портом возможности в `vulkanRequires`. Доступные имена
`androidSurface`, `swapchain`, `graphicsQueue` и `robustBufferAccess`. `needsBC` дополнительно проверяет
нужные форматы BC. Ключ отчёта учитывает требования режима и выбранный драйвер. Ключ для режима DXVK
использует прежние поля.

### Common renderer mode ids and `aliases`

Every port names its modes `gles`, `vulkan` (system driver), `vulkan-turnip` and `vulkan-panvk` (owner's decision,
24 November 2026; DXVK modes are being removed). A port that renames a mode lists its earlier ids in
`renderers.modes[].aliases`: `Spec.mode(id)` then finds the mode by an old id, and `Renderers.explicitChoice` returns
the current id, so a saved choice or a game setting from an older APK keeps working and the game receives the new id.
An alias may not repeat another mode's id or alias (`tools/launcher.py`).

### Renderer failure (owner's decision, 24 November 2026)

When the selected renderer fails, **the start stops**: no port switches to another driver or renderer by itself
(no Vulkan → GLES fallback, no Turnip → system Vulkan, no toast-and-continue). The game records the failure and ends;
the launcher then shows a dialog with the failed renderer's title (as its row shows it, with the measured API
version), what happened in plain words, the game's reason as a detail, and **"Start with <next renderer>"** /
Cancel. The next renderer is the next row after the failed one in the renderer card's order, wrapping around,
skipping rows unavailable on this device and the failed one (`Renderers.next`); an old id in the record resolves
through `aliases`. When none is left the dialog says so and offers OK only. The renderer started from the dialog is
saved as the distribution's choice exactly as the renderer card saves it (`Renderers.choose`, also
`PortHooks.setRenderer`), and the start goes through the normal Play path, so the texture checks and offers of the
new renderer apply. The offer comes once per failed start (`rendererFailureAnswered` in the launch record); the
distribution card keeps a red line "The last start stopped because <renderer> failed: <reason>" until the next
start, and Copy diagnostic report / the last-failure line say `renderer failure: <reason>`.

What counts (`RendererFailure.inRules`), for **every** renderer (system Vulkan, Turnip, PanVK, the player's own
driver, OpenGL ES):

- **did not start** (`deviceLost` false / `device_lost` 0): the driver library is missing or refused, the driver's
  identity is wrong (Turnip/PanVK not active), creating the instance, device, surface, swapchain or EGL context
  failed, a required feature is missing at run time — **before the first presented frame**;
- **GPU device lost** (`deviceLost` true): `VK_ERROR_DEVICE_LOST`, `EGL_CONTEXT_LOST`, a GL robustness reset
  (`glGetGraphicsResetStatus` ≠ `GL_NO_ERROR`) before the first presented frame or within
  `renderers.failureWindowSeconds` (default 30) after it.

A device loss after the window, or a "did not start" report after the first frame, is an ordinary crash: no dialog,
the card's last-failure line reads `renderer failure: <reason>`. The time since the first frame comes from the
writer (Java `firstFrame`, native `port_renderer_presented`), else from the wall time `firstFrame` stored
(`reachedTime`); a first frame known only from the native crash journal, without a time, counts as "after the
window".

From Java (any thread; it does not return):

```java
// the renderer could not start, before any frame
Launch.rendererFailed(this, "vkCreateDevice: VK_ERROR_INITIALIZATION_FAILED (-3)", false);
// VK_ERROR_DEVICE_LOST / EGL_CONTEXT_LOST / a GL reset
launch.rendererFailed("vkQueueSubmit: VK_ERROR_DEVICE_LOST (-4)", true);
```

It writes `files/launcher/renderer-failure-<distribution>.txt` (the renderer as started, from the launch record;
the reason; the kind; ms since the first presented frame; pid; time), opens the launcher and ends the process like
`exited(0)`. No crash report is shown for it.

From native code, [`native/replacements/renderer_failure.h`](../native/replacements/renderer_failure.h) writes the
same record to the path in `PORT_RENDERER_FAILURE` (set by `Launch.attach`) with `open`/`write`/`close` only — no
allocation, no locks, no stdio — so it may run on any thread and in a signal handler:

```c
#include "renderer_failure.h"

port_renderer_failure_init();                 /* startup, after Launch.attach: caches the path and PORT_RENDERER */
...
if (first_present_ok) port_renderer_presented();   /* eglSwapBuffers true; vkQueuePresentKHR VK_SUCCESS/SUBOPTIMAL */
...
if (result == VK_ERROR_DEVICE_LOST) {
    port_renderer_failed("vkQueueSubmit: VK_ERROR_DEVICE_LOST (-4)", 1);
    /* a thread that can call Java: return there and call Launch.rendererFailed (same record, opens the launcher);
       a signal handler or a thread without JNI: */
    _exit(1);
}
```

After a native-only exit the launcher shows the offer when it is opened next. `crash_marker.h` keeps working; a
start with a renderer failure record is reported as `renderer failure: …` before any signal, exit code or system
exit reason (`Launch.lastExit`). A port must no longer: fall back to another renderer or driver after a failed
creation, keep running on a lost device, replace a failed Turnip/PanVK load by the system loader, or show its own
toast and continue. Checks: `tests/test_renderer_failure.py` (header on the PC, aarch64/armv7 C and C++ builds and
their imports, record round trip Java ↔ native, window rule, next renderer, the dialog with stand-ins);
`tests/DeviceLauncherCheck.java` (the real dialog, the alias, the saved choice; realme RMX3851 and Lenovo TB373FU
on 24 November 2026).

**A saved choice that became unavailable before any start** (owner's decision, 24 November 2026): when the
player's saved renderer can no longer run on this device — a driver update, a removed or rejected driver, a new
requirement — the launcher switches the saved choice to a working renderer and says so once in a toast ("The
selected renderer X is no longer available here (reason). Switched to Y."). Y is the default renderer when the
driver check confirmed it here, else the first confirmed row of the list (`Renderers.replacement`). The switch
happens only on a final verdict — the driver check has reported and is not running (PanVK rows are unavailable until
then) — and not when nothing confirmed is left (the card's red note names the problem as before). The new choice is
saved like a choice in the renderer card (`Renderers.choose`, `PortHooks.setRenderer`), so the toast does not
repeat.

### Game-mode tip (`app.gameModeNotice`, formerly the HyperOS tip)

For an APK that is not on the firmware's list of games, Xiaomi, Samsung, realme/OPPO/OnePlus, vivo and HONOR systems
keep the processor and the GPU at power-saving speeds: the game stutters and has long frames at any graphics
settings, also on a flagship chip. The launcher tells the player so and names **only the tool of the device it runs
on** (`HyperOs.java`, `LauncherActivity.hyperOsTip`). It is on in every port unless `"gameModeNotice": false`.

| `Build.MANUFACTURER` | System in the title | Tool and advice | "Open …" button | Source of the names |
|---|---|---|---|---|
| `Xiaomi` with HyperOS (`INCREMENTAL` `^OS\d+\.\d+`; MIUI is left out) | HyperOS | Game Turbo (Security app → Game Turbo → add game) | the four steps below | resources of `MIUISecurityCenter` 11.5.6 on HyperOS 3 (OS3.0.0.25, POCO M2007J20CG): the tip and the resolving intent were checked on that phone on 24 November 2026 |
| `samsung` | One UI | Gaming Hub (⋮ → add games), performance profile in Game Booster | launch intent of `com.samsung.android.game.gamehome` | Samsung's support pages; **no Samsung device was tested** |
| `realme`, `OPPO`, `OnePlus` | realme UI / ColorOS / OxygenOS | Game Assistant («Мастер игр», „Spielassistent“, „Asystent gier”) → Add games, GT mode or Pro Gamer mode | action `com.oplus.games.action.desktop.space.main` in `com.oplus.games`, then its launch intent | resources and manifest of `com.oplus.games` 10.38.11 from a realme RMX3371 (realme UI 6); the tip was shown there, the package itself is disabled on that test ROM, so opening it was not checked |
| `vivo`, `iQOO` | vivo / iQOO | Ultra Game Mode (Settings → Ultra Game Mode → add game) | none (text only) | vendor guides; not tested on a device, and the tool's localized names are not known |
| `HONOR` | MagicOS | Game Manager (Settings → Apps → Game Manager → Add games) | none (text only) | HONOR's support page; not tested on a device |

The texts are `Texts.HYPEROS_*` (title and reason with the system's name) plus `HyperOs.advice` / `HyperOs.tool`
(en/ru/de/pl, another language reads English). With the tip on, the manifest's `<queries>` name
`com.miui.securitycenter`, `com.samsung.android.game.gamehome` and `com.oplus.games`. The rest of this section
describes the timing and the Xiaomi way in, which the other vendors share except for the steps of `HyperOs.open`.

- **Detection**, public API only (`HyperOs.detected`): `Build.MANUFACTURER` is `Xiaomi` in any case and
  `Build.VERSION.INCREMENTAL` matches `^OS\d+\.\d+` (`OS3.0.3.0.WNLRUXM`, `OS2.0.1.0.VNCCNXM`; MIUI's
  `V14.0.5.0.TMRMIXM` is not HyperOS).
- **When**: once per `:launcher` process, on a start from the icon, unless `State.CHOICES` holds
  `hyperos.notice.never=1`. It comes after the initialization (and after the driver check a GPU-dependent start
  waits for) and **before** `autoLaunch`: "Close", "Don't show again" and "back" go on with the automatic start,
  "Open Game Turbo" cancels it, so the player comes back to the launcher. Never with `Launch.openLauncher`
  (`EXTRA_SHOW`, also with `play`), never while `Work.busy()` or another launcher task runs or before the all-files
  access is granted (it waits and comes at the next focus gain), never over another dialog or a system request: a
  window without focus waits for it and holds the automatic start back meanwhile.
- **Content**: title, the reason and what to do (`Texts.HYPEROS_*`, en/ru/de/pl) and, when the port names it, the
  full path of the selected distribution's log (`PortHooks.logFile`), selectable for copying; without a path that
  paragraph is left out. Buttons: positive "Open Game Turbo", neutral "Don't show again" (writes
  `hyperos.notice.never=1`), negative "Close". About → "HyperOS tip at start" (shown on HyperOS only) turns the
  tip on and off again.
- **Opening Game Turbo** (`HyperOs.open`): the steps in order, up to the first `startActivity` that succeeds;
  `ActivityNotFoundException` and `SecurityException` are caught.
  1. Action `com.miui.gamebooster.action.ACCESS_MAINACTIVITY`, package `com.miui.securitycenter`, extra
     `track_gamebooster_enter_way` = `00009`: the exported `com.miui.gamebooster.ui.WelcomActivity` (no permission)
     opens the list for adding games (`SelectGameActivity` / `SelectGameLandActivity`) itself. The action
     `com.miui.gamebooster.action.SELECT_GAME` is not used: it needs `com.miui.gamebooster.access.ACTIVITY`
     (`signatureOrSystem`).
  2. The same action without the extra: Game Turbo's main screen (`GameBoosterRealMainActivity`).
  3. The explicit component `com.miui.securitycenter/com.miui.gamebooster.ui.GameBoosterMainActivity` (exported,
     no permission).
  4. `getLaunchIntentForPackage("com.miui.securitycenter")`; when nothing starts, the launcher says so
     (`HYPEROS_FAILED`).

  Steps 1–3 carry `FLAG_ACTIVITY_NEW_TASK` (Game Turbo's activities have a task affinity of their own), so "back"
  returns to the launcher. The implicit intents need no package visibility; step 4 does, so with `hyperosNotice`
  the manifest's `<queries>` also name `com.miui.securitycenter`. `WelcomActivity` may close at once by its own
  rules (Game Turbo turned off or not set up yet), which the launcher cannot detect: that is why the text says where
  Game Turbo is. The chain follows the manifest and code of `MIUISecurityCenterGlobal.apk` of `OS3.0.3.0.WNLRUXM`
  and is not checked on a device yet (that step 1 opens the list for adding games; the Security app's name in the
  Russian, German and Polish texts against the system's own).

Дистрибутив:

| Поле | Значение |
|---|---|
| `id` | `[a-z0-9_]+` |
| `title`, `version` | для карточки |
| `activity` | полное имя Activity игры этого дистрибутива |
| `theme` | цвета кнопки этого издания: `primaryFill`, `accentDark`, `playGlow`, `playParticles` (`#RRGGBB`); отсутствующие поля наследуют общую тему |
| `renderers` | какие режимы из `renderers.modes` ему доступны |
| `intro` | `{"default": true}` — показать галку «Пропускать вступительные ролики» |
| `parts[]` | части файлов: `id`, `title`, `folder` (шаблон: `{storage}`, `{files}`, `{private}`), `fixed` (порт читает часть только из этой папки — импорт копирует/переносит/распаковывает туда), `marker` (путь, по которому часть узнаётся в папке или архиве), `required` (что должно быть; папки — с `/` на конце; регистр не важен), `needed` (что брать при импорте; по умолчанию всё), `mount` (разрешить игру прямо из несжатого ZIP) |

Части нескольких дистрибутивов в одной папке архива (Heroes V: Hammers of Fate ставится поверх исходной
игры) распаковываются один раз — с тем, что нужно каждому, — в папку первого из них, и все они берут эту
папку; цели одного импорта никогда не совпадают (вторая получает `имя-2`). Папка, выбранная кнопкой
«Папка…», тоже назначается каждому найденному в ней дистрибутиву.

## 3. Манифест

- `targetSdkVersion 37`; на `<application>` — `android:icon`/`android:roundIcon` и, для игр,
  `android:appCategory="game"` (иначе на планшетах Android 16+ игнорирует ориентацию).
- Две метки — их раскрывает `tools/launcher.py`:
  - `<!-- launcher:manifest -->` внутри `<manifest>`: разрешения (All files access, уведомления,
    foreground-служба dataSync, wake lock, `ACCESS_LOCAL_NETWORK`, `INTERNET` при обновлениях) и `<queries>`
    (пикеры, браузер, пакеты DocumentsUI — без них на targetSdk ≥ 30 их не видно; with `app.hyperosNotice` also
    `com.miui.securitycenter`, the Security app that carries Game Turbo);
  - `<!-- launcher:application -->` внутри `<application>`: `LauncherActivity` (MAIN/LAUNCHER),
    `FileBrowserActivity`, `Work$WorkService`, а при Vulkan-режимах — служба пробы `Probe`
    (`android:process=":probe"`).
- У Activity игры **убрать** `MAIN/LAUNCHER` (точка входа — лаунчер); `exported="true"` можно оставить
  для `am start` из инструментов. Уже объявленные игрой разрешения не дублируются. Итог проверяется как XML.
- У Activity игры и её изданий — `android:launchMode="singleTop"`, без отдельного `android:taskAffinity`:
  все используют задачу приложения и одну карточку Recents. Процессы движков остаются раздельными.
  `Launch.attach()` и инициализация лаунчера удаляют старые дубликаты задач, сохраняя текущую;
  это не зависит от доступа к файлам и переноса настроек. При выходе закрывается Activity игры,
  а не общая задача, в которой уже открыт лаунчер.
  При возврате в живую игру лаунчер, перекрывающий её в этой же задаче, закрывается через `finish()`.
- `minSdkVersion` ниже 30 (Android 8–10, где нет «Доступа ко всем файлам»): база добавляет
  `READ/WRITE_EXTERNAL_STORAGE` с `android:maxSdkVersion="29"` (их лаунчер и спрашивает; после отказа
  «больше не спрашивать» кнопка открывает страницу приложения в настройках) и, если его нет,
  `android:requestLegacyExternalStorage="true"` на `<application>`: иначе Android 10 при targetSdk ≥ 29 не
  даст читать файлы игры по путям.
- В XML-комментариях нельзя `--` (например, `--es`): aapt2 откажется.

## 4. Сборка

```python
sys.path.insert(0, str(LAUNCHER / "tools"))
import launcher as port_launcher
prepared = port_launcher.prepare(ROOT / "android/port.json", ROOT / "android/app/AndroidManifest.xml", stage / "launcher")
shutil.copytree(Path(prepared["assets"]) / "launcher", assets / "launcher")          # port.json, build.json
run(aapt2, "compile", "--dir", ROOT / "android/app/res", "-o", stage / "resources.zip")  # значки
run(aapt2, "link", "-I", android_jar_37, "--manifest", prepared["manifest"], "-A", assets, stage / "resources.zip", "-o", base_apk)
sources = game_sources + [Path(p) for p in prepared["sources"]]                    # javac --release 8
if prepared["probe"]:                                                                # есть Vulkan-режимы
    probe = port_launcher.build_probe(stage / "probe", prepared["package"])          # → lib/arm64-v8a/ в APK
```

`build_probe(папка, пакет, ndk=None)` компилирует `native/vulkan_probe.c` clang'ом NDK (API 30,
`-Wl,-z,max-page-size=16384` для страниц 16 КБ) и возвращает путь к `libportprobe.so`; NDK ищется через
`ANDROID_NDK_HOME`/`ANDROID_NDK_ROOT`/SDK (`ndk_root()`). То же из консоли:
`python tools/launcher.py probe --package <пакет> --out <папка>`. Библиотека регистрирует JNI на
`<пакет>.Probe` и грузится только в `:probe`.

`build.json` (versionName, versionCode, коммит, время) лаунчер показывает в шапке и в «О порте».
Значки проверяются `python android/launcher/tools/icons.py check android/app/res` (см. ICONS.md).

## 5. Код игры

```java
import <пакет>.launcher.Launch;

launch = Launch.attach(this);              // onCreate, до native-кода: PORT_* в окружении процесса
launch.renderer();                          // выбранный лаунчером рендерер (также extra "renderer")
launch.language();                          // язык интерфейса лаунчера (пусто — системный)
launch.starting();                          // игра действительно стартует (снимает прошлый отказ)
launch.failed(reason);                      // игра отказалась стартовать: лаунчер покажет reason, автозапуск выключен
launch.rendererFailed(reason, deviceLost);  // выбранный рендерер не запустился / потеря GPU: без подмены рендерера,
                                            // лаунчер предложит следующий (раздел «Renderer failure»)
launch.firstFrame(rootFrameLayout);         // игра показала первый кадр: запуск засчитан, плашка обновления
launch.exited(code);                        // игра завершилась: 0 — назад в лаунчер (процесс игры закрывается)
launch.exiting(0, next);                    // то же, когда native-код сам вызывает exit() сразу после JNI-обратного
                                            // вызова: процесс не убивается (Android запишет код выхода игры);
                                            // next — дистрибутив, который лаунчер сразу запустит, или null
Launch.openLauncher(this, launch.distribution());   // пункт «Лаунчер» в меню игры
Launch.openLauncher(this, "hof", true);     // «Сменить игру»: лаунчер запускает этот дистрибутив, как кнопка
                                            // «Играть», а если он не готов — показывает, чего не хватает
Launch.ready(context);                      // id дистрибутивов, чьи файлы на месте (список для «Сменить игру»)
```

Лаунчер считает игру идущей («Вернуться в игру», автозапуск возвращает в неё без новой записи запуска),
только пока жив её процесс: задача, оставшаяся в недавних после exit() или падения, — уже не игра.

- **targetSdk 36+**: на Android 16+ система не вызывает `onBackPressed()` и не присылает `KEYCODE_BACK`;
  регистрируйте `getOnBackInvokedDispatcher().registerOnBackInvokedCallback(...)` (API 33+) и оставьте старый
  путь для устройств, где предсказуемый «назад» выключен.
- `PortHooks.rendererProblem(context, mode, gpu, driver)` запрещает конкретный режим из-за известной проблемы игры и возвращает понятную причину. База передаёт уже полученные сведения соответствующего драйвера; hook не должен запускать GPU probe или сканировать файлы. Запрет используется и строкой рендера, и проверкой Play. `rendererWarning` остаётся предупреждением без запрета. В Prey этот hook запрещает системный Qualcomm Vulkan и сохраняет Turnip отдельным выбором.
- `PortHooks` (класс из `app.hooks`): `renderer()`/`setRenderer()` — если выбор рендерера хранится в
  настройках самой игры (UT3: вкладка ANDROID), `prepare()` — свои extras для запуска, `missing()` — чего ещё
  не хватает части сверх `required` (UT3: файлы выбранного в игре языка), `migrate()` — один раз на процесс
  после получения необходимого доступа к файлам; возврат из системных настроек повторяет отложенную миграцию,
  до чтения выбора игрока: у игры был свой лаунчер — его настройки переносятся через
  `Launch.adopt(context, map)` (ключи базы: `part.<дистрибутив>.<часть>`, `option.<key>`,
  `intro.<дистрибутив>`, `renderer.<дистрибутив>`, `last`; берётся только то, чего игрок здесь ещё не выбрал).
  Упакованные библиотеки рендерера: `packedLibraries()` — имена из `libraries` режимов, которые игра везёт
  в своих assets (например, сжатыми XZ), а не в `nativeLibraryDir`; база считает их имеющимися, а игра сама
  распаковывает их при старте с этим режимом. Для проверки драйвера Turnip (`Probe`, свой процесс)
  `checkLibraries(context, mode, libraries)` возвращает папку с набором режима (распаковав его при
  необходимости; `null` — `nativeLibraryDir`), после проверки база вызывает `checkedLibraries()`, где игра
  может удалить распакованное только для проверки. Всё, что нужно `libadrenotools.so`, хукам и драйверу
  кроме системы (`libc++_shared.so`), игра загружает из этой папки сама в `checkLibraries()`: компоновщик
  ищет зависимости только в `nativeLibraryDir`. Heroes V так не держит 19 МБ DXVK/Turnip распакованными у
  игроков, которые DXVK не выбирали.
  `logFile(context, distribution)`: the full path of that distribution's current game log, which the HyperOS tip
  (`app.hyperosNotice`) shows for copying into a bug report; `null` (the default) leaves that paragraph out. Only a
  path is built, nothing is opened; it runs in `:launcher` on the UI thread.
- `TextureBackend` (класс из `textures.backend`): `scan`, `convert`, `undo`, `cancel`, `progress`, `message`
  поверх контейнера игры; карточка, фоновая работа и прогресс — в базе. `selective()` + `convert(…, sources)` —
  выборочная конвертация только форматов, которых нет у выбранного рендерера (см. «Selective conversion» в §8).
  Необязательно: `removeOriginals()` —
  удалить оригиналы после конвертации ради места (`Scan.removable` — сколько освободится, кнопка с
  подтверждением; после этого `Scan.originalsRemoved` прячет «Вернуть оригиналы»).

### Оверлей производительности

Включите `"performanceHud": true` и передайте интервалы показа игровых кадров. На чистой установке оверлей выключен. При первом включении виден только числовой FPS. Переключатель управляет всем оверлеем. Соседняя кнопка открывает диалог с отдельными флажками графика FPS, диапазона времени кадра и каждой системной строки. Выбор хранится в `hud.rows`. Сохранённые старые значения `option.fps_counter` (0, 1 и 2) читаются с прежними уровнями детализации. Выключение счётчика сохраняет набор строк.

В `GameActivity` после подготовки рендера создайте оверлей и добавьте его между поверхностью игры и
сенсорным управлением. `nativeFrameTimes` читает кадры текущего рендера. `start()` и `stop()` вызываются
на главном потоке при возобновлении и паузе игры. При удалении из окна оверлей сам прекращает обновление.

```java
import org.example.port.launcher.FpsOverlay;

// on the UI thread, with the game surface already at index 0
fpsOverlay = FpsOverlay.create(this, GameActivity::nativeFrameTimes);
if (fpsOverlay != null) {
    root.addView(fpsOverlay, 1, new FrameLayout.LayoutParams(-1, -1));
    fpsOverlay.start();
}
```

У полной формы `create` можно передать фактический ID рендера из `port.json`, текущий лимит FPS и
две строки из рендера — имя GPU и версию драйвера через `\n`. Эти поставщики вызываются в фоновом потоке.
Имена и версии Vulkan также берутся из результата проверки драйвера, если их предоставил лаунчер.

Подключите [`native/frame_times.h`](../native/frame_times.h), если в порте ещё нет истории кадров.
Инициализируйте `static PortFrameTimes frames = PORT_FRAME_TIMES_INIT;` и вызовите
`port_frame_presented(&frames, monotonic_ns)` один раз после успешного предъявления кадра. Для EGL это
успешный `eglSwapBuffers`, для Vulkan — принятый present, включая `VK_SUBOPTIMAL_KHR`. В счётчик должны
попадать уникальные кадры игры. В JNI-методе `nativeFrameTimes(int[] intervalsUs)` вызовите
`port_frame_times(&frames, buffer, length)`, скопируйте `length` элементов в Java-массив через
`SetIntArrayRegion` и верните полученное число интервалов как `jlong`. Массив оверлея содержит 304 элемента.
Порядок — от старых интервалов к новым, с нулями слева до заполнения. UT3, BioShock и The Sims 2 используют
свои существующие источники кадров через тот же интерфейс.

Мощность батареи вычисляется из мгновенных тока и напряжения. Строка `Power` показывает мощность в ваттах
и направление потока энергии через батарею. При питании от сети это значение зависит от зарядки и
режима питания устройства. Температура батареи берётся из Android, температуры CPU и GPU — из читаемых
датчиков соответствующих компонентов. Недоступные показания пропускаются. Подход к источникам метрик —
[GameNative Performance HUD](https://github.com/utkarshdalal/GameNative/blob/master/app/src/main/java/app/gamenative/ui/widget/PerformanceHudView.kt).

## 6. Native-код

- `android/launcher/native/port_env.h`: `PORT_DISTRIBUTION`, `PORT_VERSION_NAME/CODE`, `PORT_LANGUAGE`,
  `PORT_RENDERER`, `PORT_SKIP_INTRO`, `PORT_PART_<ID>`, `PORT_OPTION_<KEY>`, `PORT_TURNIP_DRIVER` (свой драйвер
  Turnip игрока, полный путь; пусто — встроенный), `PORT_CRASH_JOURNAL` (`crash_marker.h`), `PORT_RENDERER_FAILURE`
  (`renderer_failure.h`, раздел «Renderer failure»), `PORT_UPDATE_VERSION/PAGE`,
  а для частей из архива — `PORT_MOUNT_<ID>` (индекс) и `PORT_MOUNT_FD_<ID>` (открытый дескриптор архива).
  JNI не нужен, имя Java-пакета роли не играет.
- Общая опция `adpf` (`PORT_OPTION_ADPF`, «Подсказки производительности (ADPF)»): **по умолчанию `1`**
  по решению владельца от 26.11.2026. Все 14 рабочих проектов в проверенных двух каталогах объявляют её в
  `options[]`. Сохранённый выбор игрока (`0` в том числе) имеет приоритет; применяется при следующем запуске игры.
  Хост читает значение до поиска `APerformanceHint`: `0`, `false` или отсутствие переменной не открывают сессию;
  `1` / `true` разрешают её на поддерживаемом устройстве. Launcher.attach передаёт фактический выбор через окружение.
  BioShock, Crashday, The Sims 2, UT3, Cryostasis и Prey используют свои существующие нативные реализации.
  Frostpunk, Heroes V (все три издания), Painkiller (основная и обе рабочие копии), The Void / Tension,
  Split/Second и Grief Syndrome используют `native/adpf.h` (локальная копия `port_adpf.h`):
  определите `PORT_ADPF_IMPLEMENTATION` ровно в одной единице трансляции; `port_adpf_end()` вызывается
  до нативного Present, `port_adpf_begin(fps)` после Present и ограничителя кадров. В Frostpunk это игровой
  поток `dev_present`, в Split/Second — поток гостевого `VdSwap`. Цель — 75% периода кадра, чтобы оставить запас.
  `port_adpf_block(1, paused)` и `port_adpf_block(2, surface_missing)` независимо блокируют замеры и отменяют
  интервалы через смену состояния; сессию закрывает её поток при следующем вызове либо TLS-деструктор.
  API разрешается динамически, minSdk не повышается. Отрицательная preferred update rate, отсутствующий API
  или отказ createSession оставляют игру без подсказок. API 33+ само по себе не доказывает поддержку HAL.
- `android/launcher/native/zipmount.c/.h`: слой «только чтение» над несжатым ZIP — `zm_from_env("game")`,
  `zm_find` (без учёта регистра, `\` и `/`), `zm_pread`, `zm_map`, `zm_list`, `zm_sidecar_path`. Подключается
  в файловом слое хоста (`files.c`) перед обычными путями.

## 7. Пример: Unreal Tournament 3 (`pc_decomp_ut3`)

Что изменено (копии исходных файлов — `ut3/build/launcher-backup-2026-10-30/`):

| Файл | Изменение |
|---|---|
| `android/port.json` | новый: дистрибутив `ut3`, части `game` (`/sdcard/UT3/game`; `required` — `CookedPC`, `Localization` и базовые/умолчательные INI) и `images` (`/sdcard/UT3/images`, 20 PE-образов) — обе `fixed`, как их читает native-код; рендереры `gles`/`dxvk`/`dxvk-turnip` (`driver` — `libut3_turnip.so`); уборка установщиков (`directx9c`, `PhysX`, `VCRedist`, `OpenAL`); `localNetwork`; лицензии с понятными названиями |
| `android/app/res/` | новый значок: шестигранная «арена» и прицел (оригинальный, не логотип Epic), monochrome, `ic_notify` |
| `android/app/AndroidManifest.xml` | targetSdk 35 → 37, значок, метки лаунчера, у `GameActivity` убран `MAIN/LAUNCHER`, убран устаревший `requestLegacyExternalStorage` |
| `android/app/src/org/ut3/port/LauncherHooks.java` | новый: рендерер читается/пишется в `UTAndroidPort.ini` — лаунчер и вкладка ANDROID в игре всегда согласованы; `missing()` — файлы выбранного языка (`Localization/<LANG>/`, `Startup_<LANG>.upk`) |
| `android/app/src/org/ut3/port/GameActivity.java` | `Launch.attach` первым делом, `starting`/`failed` во всех ветках старта (тексты en/ru/de/pl), `firstFrame` при первом кадре, `exited` при остановке (0 → лаунчер), «назад» через `OnBackInvokedCallback`, «назад» до старта игры → лаунчер |
| `tools/build_apk.py` | платформа android-37.0, база (`android/launcher` или `../launcher`), значки, `libportprobe.so`, названия лицензий, отметка о лаунчере в квитанции (`launcher.probe_sha256`) |

Сборка (native не пересобирается, библиотека — та же, что в проверенной 0.7.0-touch):

```powershell
python tools/build_apk.py --library build/pgo-a77/libut3.so --output build/launcher-apk/ut3.apk
```

До 0.8.1-dev `android_main.c` жёстко задавал `/sdcard/UT3/game`, `/sdcard/UT3/images` и `-nosplash -nomovie`,
поэтому части были объявлены `fixed`, а галки роликов не было. С 0.8.1-dev (пересобранный `libut3.so`) хост читает
`PORT_PART_GAME` и `PORT_PART_IMAGES` (абсолютный путь; без переменной — прежние папки) и `PORT_SKIP_INTRO`
(без переменной — пропуск, `-nostartupmovies`; `0`/`false` — вступительные ролики; старт бенчмарка оставляет
`-nomovie`). В `port.json` части больше не `fixed`, у дистрибутива `intro.default: true`, `app.github` —
`phys-winner/pc_decomp_ut3`. Для самих роликов Bink хосту понадобились `GetTopWindow`/`GetWindow` в `user32.c`
и обход потока рендеринга под `-onethread` в `loading.c`.

С 0.8.2-dev UT3 играет прямо из несжатого ZIP: у части `game` в `port.json` стоит `"mount": true`;
`android/host/files.c` читает архив поверх папки-sidecar (сначала папка, потом индекс; запись файла, который
есть только в архиве, сначала копирует его в папку), `android/host/zipmount.c` — копия `native/zipmount.c`
с заголовком внутри (новый `.h` под `android/` пересобрал бы все объекты хоста UT3); Java-сторона UT3
(`GameFiles.java`) читает тот же индекс для своих INI и проверки языка. Проверено на Pixel 10: архив 9,9 ГБ,
главное меню, WAR-Torlan, бой.

С 0.1-dev (первая публичная нумерация, versionCode 1) части `images` в `port.json` больше нет: у дистрибутива одна
часть — `game`, и её `required` перечисляет `Binaries/UT3.exe` и 17 DLL. `android/host/pe_images.c` делает PE-образы
при загрузке из `Binaries` данных игры (папка или несжатый ZIP через `files.c`), перебазируя их как
`tools/pe_rebase.py`, и сверяет размер и CRC-32 каждого с `generated/input`; CRT VC80 (`msvcr80.dll`, `msvcp80.dll`
из WinSxS), которого в данных игры нет, вшит в `libut3.so` (`pe_builtin.c`). Свой драйвер Turnip игрока база передаёт
как `PORT_TURNIP_DRIVER`, а `android/dxvk/bridge.cpp` отдаёт его adrenotools вместо `libut3_turnip.so`.

### Свой драйвер Turnip

У режимов `kind: turnip` на Adreno карточка рендерера показывает драйвер и кнопки «Свой драйвер…» / «Вернуть
встроенный» (`TurnipDriver.java`). Принимается пакет adrenotools (ZIP с `meta.json`, где `libraryName` — библиотека;
без `meta.json` — единственная `.so` архива) или сама библиотека AArch64 (ELF64, `ET_DYN`, `EM_AARCH64`). Файл
копируется в `files/launcher/turnip/`, его имя и отпечаток (имя, размер, время) входят в ключ отчёта `Probe`, поэтому
проверка драйвера проходит заново уже для него (`vulkan_probe.c` грузит драйвер, заданный полным путём, из его папки
с хуками порта). В процесс игры `Launch.attach` кладёт `PORT_TURNIP_DRIVER` — полный путь к библиотеке (пусто для
встроенного), и native-код игры передаёт папку и имя в `adrenotools_open_libvulkan`.

## 8. Пример: Heroes of Might and Magic V (порт `homm5`)

Три дистрибутива в одном APK: `toe` (Tribes of the East 3.1, `org.homm5.port.GameActivity`, основной
процесс), `hof` (Hammers of Fate 2.1, `.HofGameActivity`, `:hof`) и `vanilla` (1.6, `.VanillaGameActivity`,
`:vanilla`), по одной части `game` на дистрибутив: `required` — ровно то, что проверяет `Games.installed`,
папки по умолчанию — `{storage}/game`, `game-hof`, `game-vanilla` (как у `tools/deploy.py`), `needed` —
папки, которые читает игра. Только рендерер `gles` (DXVK/Turnip выключены: ни пробы, ни библиотек), опции
`new_creature_framework` (только `toe`) и `lan_peers`, текстуры — `org.homm5.port.TexconvBackend` поверх
`libtexconv.so` (с удалением оригиналов), `autoLaunch`, `localNetwork`, `hyperosNotice`, minSdk 26.

| Что | Как |
|---|---|
| `LauncherHooks.migrate` | папки изданий, выбранное издание, ролики, NCF и LAN-адреса из SharedPreferences `launcher` старого лаунчера → `Launch.adopt`; userdata в `/sdcard/HeroesV` не трогается |
| `GameActivity` | `Launch.attach` первым делом; папка — `launch.folder("game")` (или `--es game` инструментов) → прежний `nativeStart`; `failed` при любом отказе; `starting` перед движком; `firstFrame` там, где был маркер старта; `exiting(0, next)` из `onGameExit` (движок сам вызывает `_exit`, SessionLog видит его код); «Сменить игру» — `Launch.ready` + `openLauncher(…, true)`; «назад» — `OnBackInvokedCallback` |
| `LauncherHooks.logFile` | the HyperOS tip's log: `<external storage>/HeroesV/<Games.userdata>/homm5.log` (`userdata`, `userdata-hof`, `userdata-vanilla`; the folder of `GameActivity.baseDir()`, built in the hooks because `:launcher` does not load the game's activity); `homm5.1.log` and `homm5.2.log` of the earlier sessions lie beside it |
| `tools/build_game_apk.py` | `launcher.prepare`, android-37.0, `assets/launcher`, d8 через файл аргументов (список классов длиннее 8191 символа cmd.exe), ключ `build/android/debug.keystore` не создаётся заново |

### Форматы и версии выбранного рендера

У каждого GLES-режима задайте `gles` от `3.0` до `3.2`. У нативного Vulkan укажите минимальную `vulkan` и `probe: "version"`. Для отрицательной высоты viewport в Vulkan 1.0 укажите `maintenance1: true`. Для T/P укажите библиотеку драйвера, набор hooks и минимальный Android режима. В игре загружайте выбранный пользователем путь из `PORT_TURNIP_DRIVER` или `PORT_PANVK_DRIVER`. Внешний и системный ICD проверяются независимо.

`textures.formats` задаёт измеренный список исходных форматов. `distributions[].textureFormats` переопределяет его для издания. Полный перечень от `TextureBackend.Scan.formats` имеет приоритет для выбранного набора данных. Пустой явный список означает неизвестный состав. `textures.etc2Formats` и `astcFormats` перечисляют варианты, необходимые выходу конвертера, включая размер блока и sRGB. Пустой список отключает соответствующую цель. Допустимые имена проверяет `tools/launcher.py check`. В `astcFormats` можно назвать и `EAC_R11`, `EAC_R11_SNORM`, `EAC_RG11`, `EAC_RG11_SNORM`: ASTC-конвертер, который пишет одно- и двухканальные текстуры (BC4, BC5, в том числе знаковые) в EAC, потому что у ASTC нет знаковых форматов (Prey, 24.11.2026), перечисляет их, чтобы предложение требовало то, что реально лежит в кэше. При отсутствии раздела `textures` карточка скрыта.

`textureCache: "read"` у режима означает, что его загрузчик принимает результат конвертера. `"originals"` допускает режим с сохранёнными оригиналами и отдельной копией кэша. Для конвертеров, заменяющих оригинальный архив, используйте `"incompatible"` у рендеров, которым нужен исходный файл. Для отдельного издания `distributions[].originalTextureRenderers` перечисляет режимы, которые читают только оригиналы при наличии отдельного кэша. Перед удалением оригиналов проверьте доступность именно тех режимов, которые их требуют.

**All textures supported.** Where the launcher states a renderer's texture support (the collapsed Textures header
for the selected renderer, the "Textures ·" line of each renderer row) and the renderer samples every format the game
needs (the same set the "Unsupported" list is computed from: `TextureBackend.Scan.formats`, else
`distributions[].textureFormats`, else `textures.formats`), it shows one short line in the theme's `good` colour:
"All the game's textures are supported" (`Texts.TEX_ALL_SUPPORTED`, `RendererInfo.allSupported`). A renderer not
probed yet keeps "Support not checked: …"; unknown source formats keep their own line.

**Selective conversion** (`TextureBackend.selective()`, default `false`). A backend that returns `true` promises that
`convert(game, cache, format, threads, index, fd, sources)` converts only textures whose source format is in
`sources` (TextureFormats names; `null`: all), adds them to an existing cache of the same target format, and that the
game's renderer reads the cache **per texture**, keeping the originals of every other texture. The launcher then
converts only what the selected renderer lacks (`TextureFormats.missing`), says so in the first-start offer and the
Textures card ("Only textures in these formats are converted: …"), and records what the cache covers
(`textureCovers.<data set>` in the choices; `Scan.convertedFormats`, when the backend fills it, takes precedence).
After a renderer change the first-start offer asks again only for formats the new renderer lacks and the cache does
not cover, with the cache's own target format; when the cache covers them, nothing is asked. A backend that keeps the
default converts the whole data set as before, and the offer says "This converter re-encodes all of the game's
textures (…)". A port whose conversion replaces the game's files as a whole (Frostpunk keeps the originals aside and
swaps converted files in) must keep the default. `canEncode` and the remembered "Not now" (per data set, renderer and
formats) work as before. Checks: `tests/test_texture_selection.py`, `tests/test_group_ui.py`, `DeviceLauncherCheck`.

**Required conversion** (`textures.conversionRequired`, default `false`; needs `textures.backend`). For a game whose
renderer cannot run on a driver without its original formats in a usable way (Prey: misses are encoded while
loading, with very long loads; Frostpunk's own launcher does the same for its game), the first-start offer has no
"Not now": its buttons are the conversion targets and **Cancel**, which leaves the player in the launcher without
starting and without remembering anything, so the next Play asks again; an earlier remembered "Not now" does not
skip it. When the converter makes no format the selected renderer reads, the launcher says so ("… cannot read the
game's textures …, choose another renderer") and does not start. A renderer that has every original format, or a
cache that covers what it lacks, starts as before. Checks: `tests/test_texture_selection.py`.

Общий `Launch.attach` устанавливает Java-обработчик и связывает издание с PID. Для сигнала на старых Android можно подключить `crash_marker.h` к уже существующей фатальной ветке движка. Примеры подключения и проверяемые ограничения перечислены в [нативных заменах](../native/replacements/README.md). Приёмка каждого порта описана в [рабочем промпте](PORT_SYNC_PROMPT.md).
