# qemuvmgl: 3D-ускорение для iPad в QEMU (virgl)

Статус: **всё написано, но ни разу не запускалось** (U). Первый прогон почти наверняка вскроет ошибки сборки.

## Как это устроено

```
iOS (backboardd, CoreAnimation без Metal -> OpenGL ES)
  -> sweetgl.dylib   (eagl.c: подмена EAGL, Mesa с драйвером virgl, наш winsys)
  -> ядро: QemuVMGLUserClient   (патчи 0075-0077, 0084)
  -> virtio-gpu-gl-pci в QEMU  -> virglrenderer -> видеокарта хоста
```

Идея и большая часть кода `eagl.c`/`sweetgl.c` взяты из `joranv1/ios-sailfish` (tools/sweetgl).
Там вместо virgl стоял драйвер Adreno; здесь он заменён на virgl, поверхности IOSurface
копируются на хост перед чтением и обратно после кадра.

Что где:

| Файл | Зачем |
|---|---|
| `virgl_qemuvm_winsys.c` | winsys для Mesa virgl поверх нашего IOKit user client |
| `eagl.c`, `sweetgl.c` | EAGL-прослойка и создание экрана Mesa (из sailfish, адаптировано) |
| `mesa-setup.sh`, `mesa.patch`, `ios-cross.txt.in` | настройка Mesa под iOS (только virgl) |
| `build.sh` | сборка `sweetgl.dylib` (дополняется нулями до 64 МБ) |
| `patches/0084` | ядро: ресурс virgl прямо поверх страниц IOSurface |
| `patches/0085` | ядро: ответ AMFI для dyld, без него `DYLD_INSERT_LIBRARIES` игнорируется |

## Как применить (по шагам)

**1. Собери ядро** в репо `a` (публичное, минуты бесплатные): Actions -> `xnu` -> Run workflow.
В нём уже лежат патчи 0075-0085. Скачай артефакт с ядром как обычно.

**2. Собери библиотеку** там же: Actions -> `sweetgl` -> Run workflow (поле `mesa_tag` оставь как есть).
Скачай артефакт `sweetgl`: внутри `sweetgl.dylib` (64 МБ с нулями) и `sweetgl-unpadded.dylib`. Нужен любой из них.

**3. Положи библиотеку в образ iOS.** Образ собирается на Linux или Mac (нужен sudo):

```
python3 tools/userland.py --sweetgl путь/к/sweetgl.dylib --no-boot
```

Это пересоберёт корень, положит файл в `/usr/lib/sweetgl.dylib` и пропишет в `launchd.plist`
для `com.apple.backboardd` переменную `DYLD_INSERT_LIBRARIES=/usr/lib/sweetgl.dylib`.

Если образ уже собран и смонтирован, то же самое одной командой:

```
sudo env QEMUVM_SWEETGL=путь/к/sweetgl.dylib python3 -B tools/qemuvm-root-tweaks.py ТОЧКА_МОНТИРОВАНИЯ
```

**4. Запусти с GPU:**

```
python qemuvm.py boot --live-serial --window --gpu gl
```

`--gpu gl` сам добавляет `qemuvm_gpu=1 qemuvm_gpu3d=1` в boot-args. Нужен QEMU, собранный с OpenGL и
virglrenderer (workflow `build-qemu` в ветке `qemu-custom` теперь требует их явно) и окно GTK.
С `--frame` вместе `--gpu gl` пока не проверялось.

**5. Что должно быть в serial-логе** (строки идут через /dev/null в лог ядра):

- `sweetgl: screen virgl ...` — Mesa поднялась, 3D работает;
- `qemuvmgl: no QemuVMVirtGPU service` — ядро без драйвера или без boot-args из шага 4;
- `sweetgl: virgl screen creation failed` — служба есть, но Mesa не смогла создать экран (смотри строки выше);
- нет ни одной строки `sweetgl:` — библиотека не загрузилась (шаг 3 не сделан или dyld её отверг).

**Откат:** пересобери образ без `--sweetgl` (или запускай без `--gpu gl`: без `/usr/lib/sweetgl.dylib`
в образе backboardd просто запускается как раньше).

## Если что-то упало

Пришли мне только хвост лога (последние 50-80 строк) сборки в `a` или serial-лога. Целиком не нужно.
