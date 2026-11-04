# Roadmap: mapa de épicas, hitos y división en PRs

Estado: **propuesta para revisar**. Es un plan, no un registro de lo que existe.
El alcance y la motivación están en [`initial-scope.md`](initial-scope.md)
(copia del documento de contexto inicial, citado como "§n"); este fichero dice
**en qué orden**, **qué se decide antes** y **cómo trocear cada épica en PRs
revisables**. Las fases 0-7 del §11 del documento original se mantienen como
base, con los ajustes justificados en [§7](#7-ajustes-respecto-al-documento-de-partida).

## 1. Reglas para dividir en PRs

Tomadas de la forma de trabajar de `mirrortest` (`docs/plan.md`) y
`bitwise-bus`, adaptadas a este proyecto.

- **Una PR = una unidad revisable**: orientativamente ≤ ~400 líneas de código
  propio (sin contar generado, vendorizado ni ficheros de datos), un único
  motivo para existir y **sus tests en la misma PR**.
- **Identificador**: `E<épica>.<n>` en el título, p. ej. `[E1.2] bridge: SPSC ring buffer`.
- **Interfaz antes que implementación** cuando haya dos lados (RT/web,
  servidor/lógica): la primera PR fija la interfaz y un *fake*; la segunda
  implementa. Así las épicas se pueden paralelizar sin bloquearse.
- **Definition of done (todas las PRs de código)**:
  1. `cmake --build` + `ctest` en verde con GCC **y** Clang, `-Werror`.
  2. Verde con `-fsanitize=address,undefined`; las PRs de concurrencia (E1, E4)
     además con **TSan**.
  3. Build cruzado ARM y `ctest` bajo `qemu-user` en verde (desde E0.3).
  4. Tests del camino feliz **y** de los casos límite listados en la PR
     (saturación, valores fuera de rango, wraparound, entrada malformada).
  5. Si cambia una decisión de diseño: ADR nuevo o actualizado en `docs/adr/`.
- **Reglas del lado RT** (revisión obligatoria en toda PR que toque `bridge/`):
  sin `malloc/new`, sin mutex compartido con el proceso web, sin I/O, sin
  bloqueo; cualquier saturación se resuelve descartando o rechazando (§4.2).
- **Determinismo**: ningún `unordered_*` en caminos que afecten a salida
  observable (JSON de la API, logs de auditoría, ficheros generados).

## 2. Decisiones previas (gates)

Cosas que no son código pero **bloquean** código. Cada una se cierra con un ADR
corto. La columna "Propuesta" es una recomendación, no una decisión tomada.

| ID | Decisión | Bloquea | Propuesta |
|---|---|---|---|
| D1 | Licencia del proyecto | E5.3 | **Apache-2.0**, como `bitwise-bus`, `rewind-mcu`, `bridgefex` y `mirrortest` (ya aplicada en este repo). Consecuencia: **Mongoose (GPLv2/comercial, verificar la licencia vigente como pide el §5) no es compatible** con distribuir el binario bajo Apache-2.0 (GPLv2-only es incompatible con Apache-2.0; GPLv3 sí lo es); solo entraría como adaptador opt-in, descargado en build (nunca vendorizado), o con licencia comercial. |
| D2 | Estándar de C++ | E0.1 | **C++17** para la aplicación, y `bridge/` (contrato + SPSC + seqlock) escrito en **C++11** para poder compilarse con el toolchain más antiguo que traiga el BSP o compartirse con un lado RT escrito en otro estándar. Comprobar versión de GCC del BSP antes de fijar. Referencia: `rewind-mcu` fija C++98 en lo que va a MCU; `bitwise-bus` usa C++17 y prueba su paquete instalado con un consumidor en C++11. |
| D3 | Framework de tests | E0.1 | **GoogleTest/gmock** (§10 del documento; gmock facilita los fakes de `IHttpServer`), descargado con `FetchContent` fijado por tag + commit verificado, como `mirrortest/cmake/MtDependencies.cmake`. Alternativa: doctest vendorizado (`rewind-mcu`, `bitwise-bus`), sin red en CI. |
| D4 | Formato de configuración | E3.1 | **TOML** (admite comentarios; `toml++`, cabecera única, MIT) o **JSON** con `nlohmann/json` (ya conocido de `mirrortest`; sin comentarios). Decidir en E3.1 con un parser real. |
| D5 | Front end | E8 | Preact/JS "vanilla" frente a React/Vite, con un **presupuesto de tamaño** (KB comprimidos) como criterio. Node solo en build/CI, nunca en el dispositivo (§2). |
| D6 | SoC / ARM32 vs ARM64 / kernel RT | E7.4, E0.2 | Pendiente de hardware (§12). Mientras tanto, toolchain primario **armv7 `arm-linux-gnueabihf`** (el caso más restrictivo) y aarch64 como secundario. |
| D7 | Transporte RT↔web: shm+SPSC vs socket UNIX no bloqueante | E1.6 | Shm+SPSC por defecto; el socket queda como alternativa si la tasa es baja, **decidido tras medir** con el simulador (E1.5). |
| D8 | TLS en el dispositivo vs terminación en proxy | E6.2 | Decidir con datos de CPU/RAM del hardware real (§7.3, §8). |
| D9 | Integración con el BSP (Yocto / Buildroot) | E9 | Pendiente de saber qué usa el hardware objetivo. |

## 3. Mapa de épicas

| Épica | Contenido | Fase en §11 | Depende de | Riesgo |
|---|---|---|---|---|
| **E0** Cimientos | CMake, toolchains, CI, linters, ADRs | 0 | D1-D3 | Bajo |
| **E1** Puente RT↔web | Contrato de datos, SPSC, seqlock/triple buffer, shm, simulador RT | 1 | E0 | **Alto** (corrección bajo concurrencia, ARM débilmente ordenado) |
| **E2** Servidor y API mínima | `IHttpServer`, adaptador, endpoints, OpenAPI, binario | 2 | E0 (E1 vía *fake*) | Medio |
| **E3** Configuración y perfiles | Esquema, perfiles, aplicación de recursos, systemd/cgroups | 3 | E0 (E2 para aplicar límites) | Medio |
| **E4** WebSocket y telemetría | Capa WS, *pump* con tasa limitada y backpressure | 4 | E1, E2, E3, E5.1 | Medio |
| **E5** Spike de servidor | Arnés de medida, adaptadores alternativos, ADR | 5 | E2 (E7 para latencia RT) | Medio |
| **E6** Seguridad | Auth, TLS, hardening, auditoría, fuzzing | 6 | E2, E3 | Medio |
| **E7** Validación RT | Scripts cyclictest, carga, evaluador, resultados en HW | 7 | E1.5 (E7.4 requiere hardware) | **Alto** (depende de hardware) |
| **E8** Front end | Scaffold, mock de API, vistas, empaquetado | (en 2 y 4) | E0, D5 | Bajo |
| **E9** Empaquetado BSP | Receta Yocto/Buildroot, imagen, versionado | (no en el documento) | D9, M3 | Bajo-medio |

### Grafo de dependencias

```mermaid
flowchart LR
  D["Decisiones D1-D3"] --> E0
  E0 --> E1
  E0 --> E2
  E0 --> E3
  E0 --> E8
  E1 -->|"simulador RT"| E7
  E1 --> E4
  E2 --> E3
  E2 --> E5
  E2 --> E4
  E3 --> E4
  E5 -->|"WS disponible?"| E4
  E2 --> E6
  E3 --> E6
  E4 --> E6
  E5 --> E7
  E6 --> E7
  E3 --> E9
  E7 --> E9
```

**Camino crítico:** `E0 → E1 → E2 → E5.1 → E4 → E6 → E7.4`. Se pueden hacer
en paralelo: E3.1-E3.2 y E8 (solo necesitan E0), E1 y E2 (el servidor usa un
`FakeBridge` hasta que E1 aterrice), y E7.1-E7.3 (el arnés se depura en un host
Linux cualquiera, aunque solo E7.4 valida algo).

## 4. Hitos (eventos)

Cada hito tiene un criterio verificable ("hecho cuando").

| Hito | Nombre | Hecho cuando | Épicas |
|---|---|---|---|
| **M0** | Cimientos | CI verde: GCC y Clang en host, ASan+UBSan, TSan, build armv7 con `ctest` bajo `qemu-user`. | E0 |
| **M1** | Puente probado | SPSC y snapshot pasan stress concurrente bajo TSan sin avisos; el simulador RT escribe y un proceso aparte lee por shm, con contadores de descarte correctos y coste de `push` en el lado RT acotado y medido. | E1.1-E1.5 |
| **M2** | Hello HMI | Un navegador muestra `/api/v1/status` con datos del simulador RT, y la respuesta valida contra OpenAPI; en host y bajo QEMU. | E2, E3.1-E3.2, E8.2 |
| **M3** | Perfiles aplicables | Los tres perfiles se cargan, se validan y se aplican (afinidad, `nice`, límites); unidades systemd verificadas con `systemd-analyze verify` en CI. | E3 |
| **M4** | Servidor decidido | ADR aceptado con tabla de RAM, tamaño de binario y latencia por opción, incluida la capacidad de WebSocket. | E5 |
| **M5** | Telemetría en vivo | N clientes WS reciben telemetría a tasa limitada; un cliente lento no afecta al resto ni al lado RT. | E4 |
| **M6** | Seguro | Auth, límites, hardening y (si D8 lo requiere) TLS; fuzzing del parser de peticiones y de configuración sin hallazgos abiertos. | E6 |
| **M7** | RT validado en hardware | Para cada perfil: latencia máxima RT con web bajo carga ≤ plazo definido y delta frente a la línea base ≤ umbral acordado, en una ejecución de horas (§7.4). **Puerta: hardware.** | E7.4 |

Releases sugeridas: `0.1.0` tras M2, `0.2.0` tras M5, `1.0.0` solo tras M7.

## 5. Detalle por épica y PRs propuestas

Las PRs van en orden de merge dentro de cada épica. "Casos límite" = lo mínimo
que han de cubrir los tests de esa PR.

### E0. Cimientos (M0)

| PR | Contenido | Tests / casos límite |
|---|---|---|
| E0.1 | `CMakeLists.txt` raíz, estructura de directorios del §9, librería `webhmi_core` mínima, opción `WEBHMI_WERROR`, GoogleTest vía `FetchContent` fijado y verificado. ADR-0001 (D2, D3). | Un test trivial para probar el cableado; compila con GCC y Clang. |
| E0.2 | Toolchains `cmake/toolchains/arm-linux-gnueabihf.cmake` y `aarch64-linux-gnu.cmake` con `CMAKE_CROSSCOMPILING_EMULATOR` para `qemu-user`. Reutilizar el de `bitwise-bus`. | `ctest` del test trivial bajo QEMU. |
| E0.3 | CI en GitHub Actions: matriz GCC/Clang × Debug/RelWithDebInfo, job ASan+UBSan, job TSan, job cross armv7 con `qemu-user`. Partir de `bitwise-bus/.github/workflows/ci.yml` (`permissions: contents: read`, `concurrency`). | Los propios jobs. |
| E0.4 | `.clang-format`, `.clang-tidy`, `cppcheck`, job de lint (no bloqueante al principio, bloqueante cuando esté limpio). | Lint limpio sobre el código existente. |
| E0.5 | `docs/adr/` con plantilla; hook `SessionStart` de Claude Code (como `bridgefex/.claude/hooks/session-start.sh`) que instale `cmake`, `ninja`, `clang`, `g++-arm-linux-gnueabihf` y `qemu-user` para que las sesiones en la nube puedan compilar y probar en ARM. | El hook es idempotente y no hace nada fuera de sesiones remotas. |

### E1. Puente RT↔web (M1)

Épica de mayor riesgo técnico; ver también las notas de [§7](#7-ajustes-respecto-al-documento-de-partida).

| PR | Contenido | Tests / casos límite |
|---|---|---|
| E1.1 | **Contrato de datos**: cabecera versionada (magic, versión, tamaños), structs POD de layout fijo, `static_assert` de tamaño, alineación y `is_always_lock_free` de los atómicos usados. | `sizeof`/`offsetof` fijados; rechazo de versión/magic incorrectos; compila en armv7 y aarch64. |
| E1.2 | **SPSC ring buffer** sobre memoria dada por el llamador (aún sin shm). `try_push`/`try_pop`, capacidad potencia de 2, contadores libres con máscara, descarte explícito con contador de pérdidas, atómicos `acquire/release`. | Vacío/lleno, wraparound de 32 bits, push que no cabe no altera el estado, modelo de referencia aleatorizado, **test productor/consumidor concurrente bajo TSan**. |
| E1.3 | **Snapshot "último valor"**: seqlock con RT como único escritor y web como lector (acceso por palabras atómicas *relaxed* + barreras, no `memcpy` de datos no atómicos). Para el sentido web→RT, **triple buffer** (el lector RT nunca reintenta ni espera). | Nunca se observa una lectura rota (stress con patrones autoverificables); el escritor nunca bloquea; el lector del seqlock reintenta con tope. |
| E1.4 | **Región de memoria compartida POSIX**: envoltorio RAII de `shm_open`/`mmap`/`ftruncate`, crear/adjuntar/validar cabecera, permisos restrictivos. | Dos procesos (`fork`) intercambian datos; adjuntar a región con versión errónea falla limpio; limpieza al destruir. |
| E1.5 | **Simulador del lado RT**: proceso con periodo fijo (`clock_nanosleep` absoluto), `SCHED_FIFO` opcional, escribe telemetría y consume comandos. Mide y reporta el peor caso de `push` en el lado RT. | Integración de dos procesos; sin `malloc` en el bucle (verificable con un *hook* de `malloc` en test). |
| E1.6 | **Canal de comandos web→RT**: cola SPSC inversa con validación y saturación explícita (rechazo, nunca bloqueo) y *hook* de auditoría. Aquí se cierra D7 con datos. | Saturación; comandos inválidos nunca llegan al lado RT; orden preservado. |

### E2. Servidor y API mínima (M2)

| PR | Contenido | Tests / casos límite |
|---|---|---|
| E2.1 | `IHttpServer`, tipos `Request`/`Response`/`Handler`, router y `FakeHttpServer` para tests. | Rutas, métodos no permitidos, ruta desconocida, parámetros malformados. |
| E2.2 | Adaptador **cpp-httplib** (descarga fijada y verificada), pool de hilos configurable, timeouts y tope de tamaño de cuerpo. | Integración en host con cliente real; timeout; cuerpo demasiado grande. |
| E2.3 | Interfaz `IBridgeReader` + `FakeBridge`; endpoints `/api/v1/health`, `/version`, `/status`. | Estado con y sin datos del RT; datos obsoletos (*stale*) señalizados. |
| E2.4 | **OpenAPI 3** como fuente de verdad y test de contrato que valida las respuestas reales contra el esquema. | Cada endpoint, incluidos errores. |
| E2.5 | Servir front estático (ojo: según el §5 esos métodos de cpp-httplib no son thread-safe) con soporte de `.gz` precomprimido. | Tipo MIME, `ETag`/`If-None-Match`, *path traversal*. |
| E2.6 | Cadena de **middleware** (auth como no-op configurable, límites, auditoría) para no tener que reabrir el servidor al llegar E6. | Orden de ejecución, cortocircuito. |
| E2.7 | Binario `webhmid`: arranque, señales (`SIGTERM` limpio), cableado con la shm real de E1.4. | Arranque/parada; el web sigue arrancando si el RT no está. |

### E3. Configuración y perfiles (M3)

| PR | Contenido | Tests / casos límite |
|---|---|---|
| E3.1 | Esquema + *parser* + validación de configuración (D4), con diagnósticos en lugar de excepciones. Núcleo puro, testeable en host. | Campos ausentes, tipos erróneos, rangos, claves desconocidas (error, no se ignoran). |
| E3.2 | Perfiles `dedicated`/`shared`/`minimal` como **datos** + fusión y *override*. Tests *golden*. | Cada perfil carga y valida; *override* parcial; perfil inexistente. |
| E3.3 | Capa de plataforma `IOsResources` (afinidad, `nice`, política/prioridad, `mlock`, `rlimit`) + fake + implementación Linux. | Con el fake, secuencia de llamadas esperada; en CI, afinidad real en el runner. |
| E3.4 | Aplicar al servidor límites de conexiones, WebSockets, cuerpo, buffers y timeouts. | Conexión N+1 rechazada; límites por perfil. |
| E3.5 | `deploy/`: unidades systemd por perfil (`CPUAffinity=`, `CPUQuota=`, `CPUWeight=`, `MemoryMax=`, `Nice=`, `TasksMax=`, `LimitNOFILE=`), ejemplos de `cmdline` del kernel y de partición cpuset (§7.2). | `systemd-analyze verify` en CI sobre cada unidad. |

### E4. WebSocket y telemetría (M5)

| PR | Contenido | Tests / casos límite |
|---|---|---|
| E4.1 | Capa WebSocket (interfaz `IWsServer` o extensión de `IHttpServer`) según M4. | Handshake, *ping/pong*, cierre, mensajes fragmentados. |
| E4.2 | **Telemetry pump**: consume el SPSC y reparte a N clientes con tasa limitada y configurable; *coalescing* al último valor. | Tasa respetada; N clientes; pump nunca bloquea al RT. |
| E4.3 | **Backpressure**: política por cliente lento (descartar antiguos / desconectar) con contadores observables. | Cliente que no lee; cliente que se cae a mitad. |
| E4.4 | Protocolo de mensajes versionado y esquema JSON, con test de contrato. | Versión desconocida; mensajes malformados. |

### E5. Spike de servidor (M4)

| PR | Contenido |
|---|---|
| E5.1 | **Comprobación temprana (antes de E4)**: ¿el adaptador elegido soporta WebSocket en la versión vigente? Si no, es un hallazgo bloqueante para el plan. Tabla de capacidades. |
| E5.2 | Arnés de medida reutilizable: misma aplicación mínima tras `IHttpServer`, mide RAM (RSS), tamaño de binario, latencia de petición bajo `wrk`/`hey`. |
| E5.3 | Adaptador Mongoose, **opt-in y desactivado por defecto**, descargado en build y no vendorizado (D1). |
| E5.4 | (Opcional) Adaptador Boost.Beast. |
| E5.5 | Informe + ADR de decisión; la parte de impacto sobre la latencia RT se completa con E7. |

### E6. Seguridad (M6)

| PR | Contenido | Tests / casos límite |
|---|---|---|
| E6.1 | Autenticación: hash de contraseña adecuado y sesión/token con expiración; CSRF, CORS y cabeceras de seguridad. | Contraseña errónea, token caducado, comparación en tiempo constante. |
| E6.2 | TLS (OpenSSL o mbedTLS) o terminación en proxy según D8; gestión de certificados. | Handshake; certificado caducado/ausente. |
| E6.3 | Hardening de systemd: `NoNewPrivileges`, `ProtectSystem`, `CAP_*` mínimas, sin root. | `systemd-analyze security` con umbral. |
| E6.4 | Auditoría de comandos enviados al RT: registro **no bloqueante** (nunca retiene un hilo que atienda al RT) con rotación. | Cola llena de auditoría no frena comandos. |
| E6.5 | Fuzzing (libFuzzer + ASan/UBSan) del parser de peticiones, de config y de mensajes WS. | Corpus semilla en `tests/`. |

### E7. Validación RT (M7)

| PR | Contenido |
|---|---|
| E7.1 | `tests/rt/`: scripts `cyclictest` parametrizados (duración, CPUs, plazo), salida CSV/JSON y un **evaluador** con tests unitarios que decide pasa/falla por umbral (§7.4). |
| E7.2 | Generador de carga: `wrk`/`hey` + cliente WebSocket propio + perfil de `stress-ng`. |
| E7.3 | Ensayo del arnés en un host Linux con kernel RT o VM. Depura los scripts; **no valida** nada del producto. |
| E7.4 | Ejecución por perfil en **hardware real** (horas), con resultados resumidos en `docs/benchmarks/<hardware>.md` (los datos crudos quedan fuera de git, ver `.gitignore`). **Gate: hardware (D6).** |

### E8. Front end

| PR | Contenido |
|---|---|
| E8.1 | ADR del framework y del presupuesto de tamaño (D5). |
| E8.2 | Scaffold `web/`, *build* reproducible con lockfile, **servidor mock de la API** para desarrollo sin dispositivo, job de CI. |
| E8.3 | Vistas de estado y configuración, con tests ligeros. |
| E8.4 | Vista de telemetría en vivo (tras E4.1). |
| E8.5 | Precompresión y decisión de empotrar el front en el binario o servirlo desde el sistema de ficheros. |

### E9. Empaquetado BSP (propuesto, no está en el documento original)

Receta Yocto o paquete Buildroot, tamaño en imagen, versionado, inventario de
licencias de terceros (relevante por D1). Se concreta cuando se conozca D9.

## 6. Qué reutilizar de otros repos

| Repo | Qué | Cómo |
|---|---|---|
| todos | `LICENSE` Apache-2.0 (idéntica byte a byte en los cuatro) y plantilla de `.gitignore` | Ya aplicado. Se conserva la regla de **no** poner `core` a secas (aquí hay `src/core/`) y se añade la de no ignorar `*.service.d/`. |
| `bitwise-bus` | `cmake/toolchains/arm-linux-gnueabihf.cmake`, `ci.yml` (matriz, sanitizers, `concurrency`), `package.yml` (armv7 + `qemu-user`), estructura de `docs/roadmap.md` con "hecho cuando" | Base de E0.2 y E0.3. |
| `mirrortest` | `cmake/MtDependencies.cmake` (dependencias fijadas por tag + commit verificado, offline vía `FETCHCONTENT_SOURCE_DIR_*`), `docs/plan.md` (reglas y definition of done) | Base de E0.1 y de las reglas de [§1](#1-reglas-para-dividir-en-prs). |
| `bridgefex` | `.claude/hooks/session-start.sh` | Patrón para E0.5. La sinergia del §4.3 (emitir JSON Schema/OpenAPI desde cabeceras) sería un exportador nuevo en bridgefex; no entra en el camino crítico. |
| `rewind-mcu` | `core/include/rewind/ring_buffer.h` y `tests/test_ring_buffer.cpp` | **No portar el ring buffer tal cual**: sincroniza con `volatile`, válido solo para un Cortex-M monocore, y su propio comentario indica que SMP exige atómicos con `acquire/release`. Sí sirve la idea de capacidad potencia de 2, contadores libres, *all-or-nothing* y el test de modelo de referencia aleatorizado. |

## 7. Ajustes respecto al documento de partida

Revisión técnica del documento original, sin modificarlo salvo el nombre del
repositorio en el §13 (que además dejaba de ser coherente al llevar ya el `-rt`).

1. **Orden: spike y WebSocket.** El spike (fase 5) llega después de WebSocket
   (fase 4). Si el adaptador elegido no soportara WebSocket, se descubriría
   tarde. Se añade E5.1 como comprobación previa a E4. Verificar con la
   versión vigente de cpp-httplib; no se asume.
2. **Seguridad repartida.** Dejar toda la seguridad para la fase 6 obliga a
   reabrir el servidor. Se adelantan el *middleware* (E2.6) y los límites
   (E3.4); queda para E6 lo que necesita decisiones (TLS, hash, sesiones).
3. **Seqlock y TSan (§4.2, §10).** Un seqlock con datos no atómicos es una
   carrera de datos para el modelo de memoria de C++ (comportamiento
   indefinido), y ThreadSanitizer no modela bien `atomic_thread_fence`, por lo
   que dará falsos positivos. Se plantea con palabras atómicas *relaxed* (E1.3).
   Además, el seqlock solo es seguro con el **RT como escritor**: si el RT
   fuera lector podría reintentar sin límite si el escritor es expulsado a
   mitad de escritura. Para web→RT, triple buffer.
4. **Atómicos en ARM32.** Hay que asegurar `is_always_lock_free` (en C++11 y
   14, `ATOMIC_*_LOCK_FREE == 2`). Los atómicos de 64 bits son lock-free en
   ARMv7-A pero no en núcleos anteriores, y pueden requerir `-latomic`. Los
   contadores del contrato son de 32 bits salvo justificación (E1.1).
5. **Memoria compartida entre procesos.** Solo son válidos los atómicos
   lock-free. Si algún día hace falta un mutex entre procesos: `PTHREAD_PROCESS_SHARED`
   + `PTHREAD_PRIO_INHERIT` + *robust*, y el RT no debería usarlo.
6. **Licencias (§5, §12).** Apache-2.0 y Mongoose GPLv2 no son compatibles para
   distribuir el binario (D1); la pregunta abierta del §12 queda así acotada.
7. **Fuentes (§14).** El enlace de cpp-httplib apunta a lo que parece un fork
   (`omjego/cpp-httplib`) y el de Mongoose a lo que parece un espejo
   (`git.nexlab.net`), no a los repositorios de origen. Sustituirlos al redactar el ADR del
   spike.
8. **PREEMPT_RT en ARM32 (§7.1).** El documento ya pide verificarlo. Con fecha
   de hoy puede haber cambiado desde la 6.12; se comprueba contra el kernel
   concreto del BSP, no contra la documentación genérica.
9. **Faltaban**: front como épica propia (E8), empaquetado en el BSP (E9),
   *logging* no bloqueante, inventario de licencias de terceros y fuzzing (E6.5).

## 8. Riesgos principales

| Riesgo | Mitigación |
|---|---|
| Corrección del puente en ARM (orden de memoria débil) | Atómicos con semántica explícita, TSan en CI, stress largo en armv7 bajo QEMU (aviso: QEMU no reproduce el reordenamiento real; no sustituye una prueba en el SoC). |
| Todo el valor del proyecto se demuestra en M7 y depende de hardware | Arnés listo y depurado antes (E7.1-E7.3); simulador RT que reproduce las reglas de §4.2. |
| Cambio de servidor HTTP tarde | `IHttpServer` + `FakeHttpServer` desde E2.1; comprobación de WS en E5.1. |
| Dependencias descargadas en build (red) | Fijadas por tag + commit verificado, con *mirror* offline como en `mirrortest`. |
