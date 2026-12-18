# CLAUDE.md

Fork de [gmrender-resurrect](https://github.com/hzeller/gmrender-resurrect) usado como
renderer UPnP para Audirvāna (salida PCM/DSD, mezclador ALSA opcional, instalador DietPi).

## Sistema donde corre

- **Hardware:** Raspberry Pi 4 (1 GB).
- **SO:** DietPi sobre Debian 13 (Trixie), 64 bits.
- **DAC:** Topping E30 II Lite, dispositivo ALSA `hw:CARD=Lite,DEV=0`.
  DSD nativo; el volumen se controla con el mezclador ALSA del propio DAC.
- **Renderer activo desde el 2026-12-18: Sutge-Render** (repo `~/Sutge-Render`,
  servicio `sutge-render`, habilitado al arrancar). Ver su `CLAUDE.md`.
- **Este renderer queda de reserva:** servicio `gmrender-audirvana` parado y
  deshabilitado. Solo uno puede usar el DAC a la vez. Para volver a él:
  `sudo systemctl disable --now sutge-render && sudo systemctl start gmrender-audirvana`.
  - Instalado en `/opt/gmrender-audirvana`.
  - Configuración en `/etc/default/gmrender-audirvana`.
- El `gmediarender` original de DietPi sigue instalado pero **parado**
  (`scripts/switch-renderer.sh` alterna entre ambos).
- Se trabaja como usuario `dietpi` (grupo `audio`). Sin root, salvo para
  operaciones sobre servicios. `sudo` funciona sin contraseña (por defecto en
  DietPi); el registro se lee con `sudo journalctl -u gmrender-audirvana`.
- La unidad systemd de gmrender usa `--friendly-name=HWW-RPiDSK`.

## Actualizar el servicio con un binario nuevo

`scripts/install-pi.sh` **reescribe la unidad** con `--friendly-name=gmrender-audirvana`
(cambiaría el nombre en Audirvāna), ejecuta `apt-get`, recompila el parser DSD
y deja el servicio parado. Para actualizar solo el binario (con permiso, regla 4):
```sh
make -j2      # el árbol ya está configurado con --prefix=/opt/gmrender-audirvana
sudo cp -p /opt/gmrender-audirvana/bin/gmediarender /opt/gmrender-audirvana/bin/gmediarender.bak-$(date +%Y%m%d)
sudo systemctl stop gmrender-audirvana && sudo make install && sudo systemctl start gmrender-audirvana
```

## Repositorio

- `master` es la **única** rama. No crear otras salvo que se pida.
- Código en `src/`; tests en `tests/`; instalador y scripts en `scripts/`;
  guía de instalación en `docs/PI-QUICKSTART.md`.
- Compilar (igual que la CI, `.github/workflows/upnp-ci.yml`):
  ```sh
  ./autogen.sh && ./configure && make -j2
  ```
  Esto genera `src/gmediarender` en el árbol del repo; **no** instala nada.
- Los tests unitarios se compilan aparte con `cc` (ver los pasos de la CI:
  `tests/alsa_reconnect.c`, `tests/dsd_vectors.c`, `tests/dff_pipeline.c`) y
  los de humo con Python (`tests/*.py`). Para probar el binario local usar
  `--gstout-audiopipe="fakesink sync=true"` y un puerto distinto del servicio,
  para no abrir el DAC ni chocar con el renderer en marcha.

## Compatibilidad UPnP con Audirvāna (revisión 2026-12-18)

El software está orientado solo a Audirvāna como control point. Estado de lo
que usa Audirvāna, revisado en el código y con los tests de humo:

| Función | Estado |
|---|---|
| `SetAVTransportURI` (también URI vacía para reiniciar el transporte) | Implementado |
| `SetNextAVTransportURI` (gapless, prefetch, sustituir/retirar la siguiente) | Implementado, cubierto por `tests/gapless_smoke.py` |
| `Play` / `Pause` / `Stop` / `Seek` (`REL_TIME` y `ABS_TIME`, con fracciones) | Implementado |
| `Next` (a la URI encolada) / `Previous` (error 711: la cola es de Audirvāna) | Implementado |
| `GetTransportInfo`, `GetPositionInfo`, `GetMediaInfo`, `GetCurrentTransportActions` | Implementado; la URI terminada se mantiene hasta que Audirvāna la cambia |
| Eventos `LastChange` (AVTransport y RenderingControl) | Implementado |
| `GetVolume`/`SetVolume`/`GetMute`/`SetMute`/`GetVolumeDB(Range)` | Por el mezclador ALSA del DAC (`--gstout-alsa-mixer-control`) |
| Errores HTTP, reanudación y seek por rangos de bytes | Cubierto por `tests/http_pcm_smoke.py` |
| PCM: `audio/wav`, `audio/x-wav`, `audio/x-flac`, etc. | Anunciado en `SinkProtocolInfo` |
| DSD nativo: `audio/dff`, `audio/x-dff` (solo con `--gstout-dsd-mode=native`) | Anunciado; DSF no está soportado |
| DSD256/DSD512 nativo (Audirvāna hace el upsampling) | Corregido el 2026-12-18 en `src/alsa_dsd_sink.c`; verificado con Audirvāna real: el E30 II Lite recibe `DSD_U32_BE` a 705600 Hz (DSD512) |

**DSD por encima de DSD128.** GStreamer 1.24–1.26 (`gst_alsa_detect_dsd_rates`)
compara la tasa DSD en *bytes* con la de ALSA en *palabras* (`DSD_U32_BE` = 4 bytes),
así que con el E30 II Lite (ALSA hasta 768 kHz) solo anunciaba DSD64/128 y
DSD512 fallaba con `Missing decoder: audio/x-dsd ... rate=2822400`.
`GmAlsaDsdSink` (subclase de `alsasink`, solo en modo `native`) sondea ALSA antes
de abrir el dispositivo con la tasa en palabras y corrige solo las tasas DSD de
`get_caps()`. La configuración del dispositivo y los datos siguen siendo los de
`alsasink`: sin conversión ni cambios de bits. Al arrancar, el registro muestra
`alsa-dsd: DSDU32BE on hw:...: DSD64 ... DSD512`. `tests/dff_pipeline.c` admite la
frecuencia DSD como segundo argumento (p. ej. `22579200` para DSD512).

Cambio de esta revisión: `SinkProtocolInfo` anuncia ahora **solo tipos `audio/*`**
(87 en esta Pi en lugar de ~330 con vídeo, imágenes y subtítulos). Se puede
ampliar con `--mime-filter audio,video`; `+tipo`/`-tipo` siguen funcionando.
Instalado en el servicio el 2026-12-18.

Límites conocidos: no se ha probado con Audirvāna real en esta revisión (solo
tests de humo con `fakesink`). El README recoge las pruebas reales anteriores
(PCM, DSD64 nativo y volumen ALSA con D10s y E30 II Lite). La compatibilidad
«total» no se puede garantizar sin la especificación de Audirvāna; anotar aquí
cualquier fallo observado con la app.

## Reglas

1. **Bit-perfect.** La señal debe llegar al DAC sin alterar: nada de
   conversiones de formato, dither, mezcla ni efectos en el camino de audio.
   Salida directa a `hw:`, nunca a `plughw:`, `default`, dmix ni PulseAudio/PipeWire.
2. **Sin remuestreo.** La frecuencia y la profundidad de bits de origen se
   mantienen; DSD sale como DSD nativo (no DoP ni conversión a PCM).
   No añadir `audioresample`, `audioconvert` con cambio de formato, ni nada
   equivalente.
3. **Sin volumen por software.** El volumen solo se controla con el mezclador
   ALSA del DAC. No usar el elemento `volume` de GStreamer ni escalar muestras.
4. **No tocar el servicio en marcha sin preguntar.** Antes de hacer
   `systemctl start/stop/restart/enable/disable`, ejecutar
   `scripts/install-pi.sh` o `scripts/switch-renderer.sh`, modificar
   `/opt/gmrender-audirvana` o `/etc/default/gmrender-audirvana`, o abrir el
   DAC directamente, **pedir confirmación explícita**. Leer estado
   (`systemctl status`, `journalctl`, `aplay -l`, `/proc/asound/...`) sí está
   permitido.
