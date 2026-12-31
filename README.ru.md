# LEGO Dimensions PC Enhanced

[English](README.md) | **Русский** | [Português (архив апстрима)](README.pt-BR.md)

Неофициальный нативный порт PS4-версии **LEGO Dimensions** (`CUSA01176` EU / `CUSA00935` US, обновление `01.24`) на **Windows x64 и Linux x86-64**.  
Это развиваемый форк [`vascon-es/lego-dimensions-pc`](https://github.com/vascon-es/lego-dimensions-pc), продолжающий работу после финального релиза апстрима `v4.5.3` с полноценной нативной поддержкой Linux и крупными улучшениями производительности, рендера, апскейлеров, ультрашироких экранов, `LegoToypad` и стабильности.

Это **не эмулятор PS4**: исполняемый файл игры работает напрямую на процессоре ПК, системные библиотеки PS4 переписаны под Windows, графика GCN транслируется в Vulkan 1.3, а шейдеры предварительно переводятся из вашего собственного дампа.

> **Файлы игры не включены.** Для запуска нужен собственный расшифрованный дамп PS4-версии (`CUSA01176` или `CUSA00935`, v01.24) и ваши DLC. `eboot.bin`, системные модули, сейвы и `nvngx_dlss.dll` в состав релиза не входят.

---

## Что нового в Enhanced

- **Нативный порт под Linux x86-64:** полноценная нативная сборка (SDL3 + Vulkan 1.3, видео через FFmpeg, физический ToyPad через `hidraw`, нативные Qt6-версии `LegoDimensionsLauncher` и `LegoToypad` с Quick-Swap IPC, Discord Rich Presence через Unix-сокеты) — без Wine и Proton.
- **Конвейерный рендер и оптимизации VRAM:** 3-ступенчатый пайплайн (Game → Async Submit → Render Thread, 2 frames in flight), буферы геометрии и констант в `DEVICE_LOCAL` VRAM, батчинг барьеров и оптимизации GNM Submit — **+35–94% FPS** в тяжёлых CPU-сценах и кратное снижение статтеров.
- **Горячее применение настроек без перезапуска:** `Render Scale` (`50%–200%`), разрешение окна, целевое разрешение апскейла, анизотропная фильтрация, апскейлер и сглаживание применяются сразу в игре.
- **NVIDIA DLSS 4 / DLAA и нативный UI:**
  - Динамическая поддержка **NVIDIA DLSS 4 / DLAA** (автовыбор CNN Preset E для RTX 20/30 и Transformer для RTX 40/50), а также **AMD FSR 1 / 3 / 4**, **Intel XeSS 3.0** и **TAA x16**.
  - **Native-Resolution UI Separation (UI-SEP):** апскейлеры и темпоральное сглаживание работают только на 3D-сцене, а HUD, субтитры, портреты и 3D-сердечки рендерятся чётко в нативном разрешении без замыливания при движении.
  - Чтобы включить DLSS 4 / DLAA, положите свою библиотеку `nvngx_dlss.dll` в папку `build\` рядом с `lego_dimensions.exe`.
- **Ultrawide (21:9+) и исправления графики:** исправлены обрезка рамок портретов в диалогах, растянутый экран загрузки шейдеров, миникарта, фоны мануалов сборки, горизонтальные полосы SSAO в 1440p и пунктирные контуры (cel-outline) в Adventure Time / Teen Titans Go на разрешениях выше 1080p.
- **Нативная интеграция LegoToypad:** в комплект входит обновлённый [`LegoToypad`](https://github.com/ITSeniy/LegoToypad) с IPC без потери фокуса окна, неблокирующим TCP-сервером и управлением с геймпада (**короткое нажатие `SELECT/BACK`** — быстрый Quick-Swap HUD; **удержание ≥ 350 мс** — полный каталог).
- **Discord Rich Presence:** встроенный IPC без сторонних DLL (Windows Named Pipe / Linux Unix-сокет) — показывает текущий мир/уровень/арену (100% базы + Year 1/2 DLC), активные фигурки на Toy Pad, счётчик игроков в онлайн-комнате и прогресс трофеев, с горячим переключателем в `F1` и лаунчере.
- **Ремап клавиатуры, Mouse Look и QoL:** настройка клавиш в секции `[keys]` файла `launcher.ini`, живой переключатель `MOUSE LOOK` (`OFF` / `HOLD RMB` / `ALWAYS`) и `MOUSE SENSITIVITY` в `F1`, кнопка `QUIT TO DESKTOP` в `F1`, а также окно отчёта о краше с предзаполненной ссылкой на GitHub Issue и логом сессии.
- **Встроенные профайлеры:** **F6** — GPU-профайлер проходов и пропускной способности, **F7** — профайлер CPU и пайплайна кадра.
- **Стабильность и QoL:** исправлены краш `Ngs2WatchThread`, краш `MEM1_out_of_memory` при старте, чёрные стриминговые текстуры, честный фреймпейсинг 30/60 FPS, поддержка `es-mx`, сортировка сейвов, слияние `trophies.dat` и устойчивость апдейтера к лимитам GitHub API.

Полный список изменений — в [CHANGELOG.md](CHANGELOG.md).

---

## Скачать

Установщик `LEGO_Dimensions_PC_Setup.exe` или портативный архив `LEGO_Dimensions_PC_Portable.zip` доступны на странице **[Releases](../../releases)**.

> **Опциональный мод локализации ES/IT:** начиная с `v4.5.4`, пакет озвучки и текста `mods\idiomas_ps3_es_it` (~1,08 ГБ) не вшивается в основные релизные архивы, благодаря чему обновления весят ~180 МБ. Если мод уже установлен у вас, автоапдейтер его не удалит.

---

## Системные требования

- **ОС:** Windows 10 (1803+) / Windows 11 (64-bit) либо Linux x86-64 (Vulkan 1.3 + SDL3; Qt6 для нативного лаунчера и ToyPad).
- **Видеокарта:** поддержка Vulkan 1.3 и актуальные драйверы (проверено на AMD Radeon и NVIDIA GeForce RTX).
- **ОЗУ:** рекомендуется 16 ГБ (на 8 ГБ возможны подфризы).
- **Дамп игры:** `CUSA01176` (EU) или `CUSA00935` (US) **v01.24** — объединённый (`data\chunk1\PATCH.DAT`) либо база + отдельная папка `*-patch` (структура shadPS4). Файлы `.pkg` можно распаковать прямо из лаунчера (**Tools → Extract PKG...**).
- **Опционально:** DLC (структура `addcont` из shadPS4), геймпады Xbox / PlayStation / Switch (до 4 игроков в локальном сплит-скрине), физический USB Toy Pad или встроенный `LegoToypad`.

---

## Быстрый старт

1. Запустите `LEGO_Dimensions_PC_Setup.exe` или распакуйте `LEGO_Dimensions_PC_Portable.zip` и откройте **`LegoDimensionsLauncher.exe`**.
2. В **Settings** выберите папку с дампом игры (отдельная папка патча и DLC подхватятся автоматически, если лежат рядом).
3. Нажмите **Prepare game** (только при первом запуске — конвертирует `eboot.bin` и переводит шейдеры в Vulkan, занимает ~20–60 минут в зависимости от CPU).
4. Нажмите **PLAY**.
5. Для получения новых версий используйте **Tools → Check updates** в лаунчере.

---

## Переезд с оригинального порта (`vascon-es`)

**Повторно запускать Prepare (20–60 мин) не нужно.** Все сохранения, трофеи, моды (включая `mods\idiomas_ps3_es_it`), настройки (`launcher.ini`), `portal.json` и скомпилированные шейдеры (`eboot.bin.elf`, `aot_pairs.pak`) полностью совместимы.

- **Способ 1 — через установщик в 1 клик (рекомендуется, подходит и для установленной, и для портативной версии):**
  1. Закройте игру, лаунчер и LegoToypad.
  2. Скачайте и запустите **`LEGO_Dimensions_PC_Setup.exe`** со страницы **[Releases](../../releases)**.
  3. Установщик сам найдёт прежнюю папку (либо укажите существующую папку через **Browse...**), переключится в режим **UPDATE**, сохранит все сейвы, моды, конфиги и подготовленные шейдеры, очистит старый `tools\python` и переведёт встроенный **Check updates** на этот форк.
  4. Нажмите **Open Launcher** → **PLAY**.
- **Способ 2 — вручную через Portable-архив:**
  1. Закройте игру, лаунчер и LegoToypad.
  2. Удалите старую папку `tools\python` внутри вашей папки порта (чтобы не смешались разные версии Python).
  3. Распакуйте содержимое `LEGO_Dimensions_PC_Portable.zip` поверх существующей папки с заменой файлов.
- **Способ 3 — через консоль (если уже стоит `v4.5.3`):**
  После публикации релиза выполните в папке порта:
  ```bat
  set LD_REPO=ITSeniy/lego-dimensions-pc && tools\python\python.exe tools\setup\atualizar.py
  ```

---

## Горячие клавиши в игре

| Клавиша / кнопка | Действие |
|---|---|
| `F1` / `L3 + R3` | Внутриигровое меню графики, звука и настроек порта |
| `SELECT` / `BACK` (коротко) | Быстрое меню перестановки фигурок (Quick-Swap HUD) |
| `SELECT` / `BACK` (удержание ≥ 350 мс) | Полный каталог персонажей и транспорта LegoToypad |
| `F3` / `F4` | Подключение / управление комнатой онлайн-мультиплеера (alpha) |
| `F5` | Настройки изображения и цветокоррекции в реальном времени |
| `F6` | GPU-профайлер проходов (`Shift+F6` сброс, `Ctrl+F6` сохранить лог) |
| `F7` | CPU-профайлер и тайминги пайплайна (`Shift+F7` сброс, `Ctrl+F7` сохранить лог) |
| `F10` | Компактный счётчик FPS, времени кадра и телеметрии железа |
| `F11` | Переключение полный экран / окно |

---

## Возможности и утилиты

- **Онлайн-мультиплеер (Alpha):** до 16 игроков в приватной комнате, прямое P2P-соединение, общий прогресс кампании/мира и чат (`F3`/`F4`). Работает через публичный релей (`wss://lego-dimensions-mp-server.onrender.com`) или собственный Node.js-сервер ([tools/mp_server](tools/mp_server/README.md)).
- **Моды и Anomaly Loader:** поддержка PS4/shadPS4 `.HDR/.DAT`-паков, распакованных файлов и модов [Anomaly](https://github.com/connorh315/anomaly) без изменения оригинального дампа.
- **LD PC Transfer:** перенос сохранений между портом, PS4/shadPS4, Xbox 360 (Xenia), Wii U (Cemu) и PS3 (RPCS3, экспериментально).
- **Физический и виртуальный ToyPad:** работает с настоящим USB Toy Pad (стандартный HID-драйвер Windows), встроенным `LegoToypad` и `assets\portal.json`.

---

## Сборка из исходников

### Windows
Нужны **Visual Studio 2022+** (инструменты C++ и **clang-cl**), **CMake**, **Ninja** и **Python 3**. Заголовки Vulkan уже в репозитории; [Vulkan SDK](https://vulkan.lunarg.com/) опционален для сборки самого порта (нужен только для пересборки `tools/shader_compiler_tool` или слоёв валидации).

```bat
build.bat                    :: собирает build\lego_dimensions.exe и pkg_extractor.exe
ctest --test-dir build --output-on-failure
tools\dist\build_dist.bat    :: собирает лаунчер, каталог, конвертер сейвов и установщик
python tools\dist\montar.py  :: упаковывает Portable.zip и Setup.exe в dist\
```

Для включения локализационного мода ES/IT в сборку передайте `--include-es-it` скрипту `montar.py` (при необходимости укажите путь через `LD_LOCALIZATION_DIR`).

### Linux (x86-64)
Нужны **Clang** или **GCC** (C++20), **CMake**, **Ninja**, **pkg-config**, **SDL3**, а также опционально **Qt6** (Widgets/Network для `LegoDimensionsLauncher` и `LegoToypad`), **FFmpeg**, **Cairo/Pango**, **OpenSSL**, **libcurl** и **hidapi-hidraw**.

```bash
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=ON
cmake --build build-linux -j
ctest --test-dir build-linux --output-on-failure
```

---

## Авторы и лицензия

- Оригинальный порт: [**vascon-es**](https://github.com/vascon-es/lego-dimensions-pc).
- Форк Enhanced: [**ITSeniy**](https://github.com/ITSeniy/lego-dimensions-pc).
- Лицензия **GPL-2.0** — подробности в [LICENSE](LICENSE) и [THIRD_PARTY.md](THIRD_PARTY.md).

**Отказ от ответственности:** Некоммерческий фанатский проект, не связанный с LEGO Group, TT Games, Warner Bros. Games или Sony Interactive Entertainment. Используйте только с собственной легально приобретённой копией игры.
