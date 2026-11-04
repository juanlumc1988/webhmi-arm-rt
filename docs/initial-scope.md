# Interfaz web embebida para dispositivo ARM con convivencia Real-Time

> Documento de contexto para iniciar una sesión de Claude Code en GitHub.
> Estado: **idea / diseño previo**. No hay hardware definido todavía. Fecha: 2026-11-04.
> Autor: Juanlu (ingeniero de software embebido, C/C++, ARM, Linux embebido).

---

## 1. Resumen

Un dispositivo ARM con Linux embebido sirve una **interfaz web (HMI)** a cualquier navegador de la red, sin instalar nada en el cliente. El objetivo central y diferencial es que **el servidor web no comprometa los plazos de los procesos de tiempo real** que corren en la misma máquina, y que su consumo de recursos sea **configurable** según haya o no cargas RT.

Preferencias de ingeniería: soluciones **conocidas, robustas, concisas y con tests unitarios**. Mejor tecnología probada que innovadora. C++ moderno (C++11/14/17/20) es bienvenido si no compromete la portabilidad al toolchain ARM.

## 2. Aclaración de contexto web (para no arrastrar confusiones)

- **React**: librería de front end (navegador). **Next.js** es un meta-framework sobre React.
- **Django**: framework de back end en Python (no front). **FastAPI**: back end Python para APIs, en auge.
- **Node.js**: runtime de JavaScript fuera del navegador, no un framework. Frameworks sobre Node: Express, Fastify, NestJS.
- Para este proyecto **no se necesita Node ni Python en el dispositivo**: el back end es C/C++ nativo y el front es estático (HTML/JS compilado), servido desde el propio dispositivo o desde un servidor ligero.

## 3. Objetivos y no-objetivos

**Objetivos**
1. Servir un front estático y una API (REST/JSON + WebSocket para telemetría) desde el dispositivo.
2. Aislar el servidor web del dominio RT: ni jitter ni latencia adicional apreciable en las tareas RT.
3. **Perfiles de recursos configurables** (ver §6) para adaptarse a la carga RT existente.
4. Cross-compilación reproducible a ARM (CMake + toolchain file) y tests ejecutables en host y en QEMU.
5. Seguridad básica razonable (TLS, autenticación, límites).

**No-objetivos (por ahora)**
- Garantías hard real-time certificables ni uso en funciones de seguridad crítica.
- Un framework de UI propio. El front es un proyecto web estándar y desacoplado.
- Exposición directa a internet sin proxy/VPN/firewall.

## 4. Arquitectura propuesta

```
        Navegador (red local)
               │  HTTPS / WSS
               ▼
   ┌──────────────────────────┐   cores "housekeeping" (no RT)
   │  Proceso WEB (SCHED_OTHER)│
   │  - servidor HTTP/WS       │
   │  - API REST (JSON)        │
   │  - front estático         │
   └─────────────▲────────────┘
                 │  IPC desacoplado (ver 4.2)
   ┌─────────────┴────────────┐   core(s) aislado(s)
   │  Proceso(s) RT           │
   │  (SCHED_FIFO/DEADLINE)   │
   │  - control / adquisición │
   └──────────────────────────┘
```

### 4.1 Decisión clave: **procesos separados**, no hilos en el mismo proceso
- Permite prioridades, afinidad de CPU, cgroups y límites de memoria **distintos** y vigilar/reiniciar el web sin tocar el RT.
- Un fallo, fuga o parada del web nunca derriba el lazo de control.

### 4.2 Puente RT ↔ Web (el punto más delicado)
Reglas para el lado RT:
- **Nunca** bloquear en un mutex compartido con el proceso web; **nunca** `malloc/new` ni I/O de red/disco en el camino RT.
- Preferir estructuras **lock-free**: ring buffer SPSC en memoria compartida POSIX (`shm_open` + `mmap`) para eventos/telemetría, y **seqlock** o doble buffer para "último valor/snapshot".
- Comandos web → RT: cola SPSC inversa, con validación y saturación explícita (descartar o rechazar, nunca bloquear).
- Si en algún punto hay que usar mutex entre prioridades distintas: `PTHREAD_PRIO_INHERIT` y secciones críticas mínimas (evitar inversión de prioridad).
- Alternativa más simple si la tasa es baja: socket UNIX no bloqueante, con el RT usando `MSG_DONTWAIT` y buffers preasignados. Decidir tras medir.

Contrato de datos: definir las estructuras compartidas como **POD con layout fijo** (`static_assert` de tamaño/alineamiento, versionado en cabecera) y documentadas.

### 4.3 API hacia el navegador
- **REST/JSON**: configuración, estado, comandos puntuales, versión, health.
- **WebSocket** (o SSE si solo es unidireccional): telemetría periódica, con tasa **limitada y configurable**.
- Esquema de la API descrito en **OpenAPI** (o JSON Schema) como fuente de verdad, con tests de contrato.
- Posible sinergia (idea, no requisito): el generador **Bridgefex** podría emitir esquema JSON/OpenAPI desde los `.h`. Solo explorar si encaja.

## 5. Elección del servidor HTTP (a decidir con un spike)

| Opción | Modelo | Licencia | Notas |
|---|---|---|---|
| **cpp-httplib** | Header-only C++11, pool de hilos | MIT | Muy simple. El pool es configurable en compilación (`CPPHTTPLIB_THREAD_POOL_COUNT`) y se puede sustituir por un task queue propio en ejecución. TLS vía OpenSSL. Ojo: los métodos de servir ficheros estáticos no son thread-safe según su README. |
| **Mongoose** (Cesanta) | C, bucle de eventos **monohilo asíncrono** | GPLv2 / comercial | Huella muy pequeña; encaja bien con "un solo hilo anclado a un core". **Verificar licencia vigente** antes de adoptarlo en producto comercial. |
| **Boost.Beast / Asio** | C++, asíncrono | BSL | Control fino, más código y dependencias. |
| **Drogon / Crow** | C++, frameworks completos | MIT / BSD | Más funcionalidades, más huella; evaluar si compensa. |

Criterio de partida: **servidor monohilo/event-loop (o pool pequeño y configurable) anclado a cores no-RT**. Hacer un spike comparando cpp-httplib vs Mongoose midiendo RAM, tamaño de binario, latencia de petición y, sobre todo, **impacto en latencia RT** (§7).
La abstracción `IHttpServer` propia debe permitir cambiar de implementación sin tocar la lógica de aplicación (también facilita tests).

## 6. Perfiles de recursos configurables

Idea: un fichero de configuración (YAML/TOML/JSON, validado al arranque) elige un **perfil** y permite sobrescribir parámetros. El mismo binario cubre todos los casos.

| Perfil | Cuándo | Qué hace el web |
|---|---|---|
| **dedicated** | Sobran cores; el RT está aislado | Pool de hilos mayor; sirve en cores no aislados; telemetría a tasa alta |
| **shared** (por defecto) | RT presente y recursos medios | 1–2 hilos, `SCHED_OTHER`, `nice` alto, tope de conexiones, tasa WS moderada |
| **minimal** | RT exigente, CPU/RAM muy justos | 1 hilo (event loop), conexiones máximas muy bajas, tasa WS baja, front precomprimido, sin TLS en el dispositivo si hay proxy aguas arriba |

Parámetros configurables (mínimo): nº de hilos, afinidad de CPU, política/prioridad de planificación, `nice`, nº máximo de conexiones y de WebSockets, tasa de telemetría (Hz), tamaño máximo de petición/cuerpo, tamaño de buffers, timeouts, límite de memoria, nivel de log.

Los límites **duros** deben aplicarse también desde fuera de la aplicación (defensa en profundidad), p. ej. con systemd/cgroups v2:
`CPUAffinity=`, `CPUQuota=`/`cpu.max`, `CPUWeight=`, `MemoryMax=`, `Nice=`, `TasksMax=`, `LimitNOFILE=`.
Las unidades systemd por perfil se generan o se incluyen en el repo.

## 7. Requisitos de plataforma para convivencia RT (investigado)

> Las cifras de hardware **no tienen un mínimo universal**: dependen de la carga RT y del plazo exigido. Lo que sigue son principios verificados y criterios de partida a validar con medición en el hardware real.

### 7.1 Kernel
- **PREEMPT_RT está integrado en el kernel mainline desde Linux 6.12** (fusionado el 20-sep-2024), inicialmente para **x86, x86_64, RISC-V y ARM64**. Para **ARM de 32 bits** (p. ej. familias i.MX6) no figuraba en esa lista: habrá que verificar si el kernel del BSP/fabricante incluye el parche RT correspondiente.
- Es una solución de tiempo real **blando pero determinista**, no apta para funciones de seguridad crítica certificables (según las fuentes consultadas). Para esos casos se usa un RTOS/co-procesador aparte.
- Opciones de config a revisar: `CONFIG_PREEMPT_RT`, `CONFIG_NO_HZ_FULL`, `CONFIG_HIGH_RES_TIMERS`, `CONFIG_CGROUPS`/cpuset, y desactivar lo que añade latencia (depuración pesada, etc.).

### 7.2 Aislamiento de CPU (documentación del kernel, `cpu-isolation`)
- Parámetros de arranque de referencia: `nohz_full=<cpus> irqaffinity=<resto> isolcpus=managed_irq,<cpus>`. `nohz_full` requiere `CONFIG_NO_HZ_FULL`, y una CPU `nohz_full` debe ejecutar **una sola tarea** para que sirva.
- Para el aislamiento de scheduler, la doc recomienda **cpuset isolated partitions de cgroup v2** (reconfigurables en ejecución) frente a `isolcpus=domain`.
- Mover las IRQ fuera de los cores RT (`irqaffinity`, `/proc/irq/*/smp_affinity`).
- En el proceso RT: `mlockall(MCL_CURRENT|MCL_FUTURE)`, prefault de pila/heap, sin fallos de página en el camino crítico.

### 7.3 Criterios de partida de hardware (estimaciones de ingeniería, a validar)
- **CPU**: ideal **≥2 cores** (uno aislado para RT, otro "housekeeping" para sistema y web). Con 1 core es posible solo con web en prioridad mínima, carga RT ligera y perfil `minimal`; más frágil. Con ≥4 cores hay holgura para perfil `dedicated`.
- **RAM**: el servidor C/C++ en sí ocupa poco (del orden de cientos de KB a pocos MB); lo que más pesa es **TLS, buffers por conexión y el resto del sistema**. Dimensionar contando conexiones máximas × buffers + TLS, y fijar `MemoryMax`.
- **Flash**: un front estático minificado y comprimido suele ser pequeño frente al resto de la imagen; el binario del servidor, de KB a pocos MB según opción y TLS.
- **Red**: preferir Ethernet con IRQ asignable a core no-RT. Cuidado con drivers/Wi-Fi que generen mucho tráfico de IRQ.
- Considerar **proxy inverso/terminación TLS fuera del dispositivo** si la CPU va muy justa.

### 7.4 Protocolo de validación (aceptación)
1. Línea base: `cyclictest` (rt-tests) en el sistema sin web → latencia máx. y percentiles.
2. Con web activo en cada perfil y **bajo carga** (`wrk`/`hey`/script con N clientes + WebSockets abiertos) y estrés de fondo (`stress-ng`).
3. Criterio: la latencia máxima RT con web **no excede el plazo RT definido** (parametrizable) y el incremento frente a la línea base queda por debajo de un umbral acordado. Ejecutar el tiempo suficiente (horas) para capturar máximos.
4. Documentar resultados por perfil y hardware en `docs/benchmarks/`.

## 8. Seguridad (mínimos)
- TLS (OpenSSL o mbedTLS según huella) o terminación en proxy. Certificados gestionables.
- Autenticación (usuario/contraseña con hash adecuado, o token) y sesión con expiración; CSRF/CORS configurados; cabeceras de seguridad.
- Límites: tamaño de petición, conexiones por IP, rate limiting básico, timeouts. Validación estricta de toda entrada antes de pasar al lado RT.
- Principio de mínimo privilegio: proceso web **sin root**, `CAP_*` justas, sandbox con systemd (`ProtectSystem`, `NoNewPrivileges`, etc.).
- Registro de auditoría de comandos enviados al RT.

## 9. Estructura sugerida del repositorio

```
/
├─ CMakeLists.txt, cmake/toolchains/arm-*.cmake
├─ include/, src/
│  ├─ core/        # lógica sin dependencias de plataforma (testeable en host)
│  ├─ bridge/      # puente RT<->web (SPSC, seqlock, shm)
│  ├─ http/        # IHttpServer + adaptadores (cpp-httplib, Mongoose...)
│  ├─ api/         # rutas REST/WS, validación, esquema
│  └─ config/      # carga/validación de perfiles
├─ web/            # front estático (build -> dist/), mock de API
├─ deploy/         # unidades systemd por perfil, cgroups, ejemplos de cmdline
├─ tests/          # unit/, integration/, rt/ (cyclictest scripts)
├─ docs/           # arquitectura, benchmarks, decisiones (ADR)
└─ .github/workflows/  # CI
```

## 10. Estrategia de tests
- **Unitarios (GoogleTest)** en host: puente SPSC/seqlock (incluidos tests concurrentes con ThreadSanitizer), validación de config y perfiles, parsing/validación de API, límites y saturación.
- **Fakes/mocks** para `IHttpServer` y para el lado RT, de modo que la lógica se pruebe sin red ni hardware.
- **Integración**: servidor real en host contra cliente HTTP/WS; tests de contrato contra OpenAPI.
- **ARM**: cross-compilación en CI y ejecución de unitarios con `qemu-user` (o `qemu-system` para integración).
- **Sanitizers** (ASan/UBSan/TSan) en CI host; análisis estático (clang-tidy, cppcheck).
- **RT** (en hardware real, manual o en banco): scripts de `cyclictest` + carga según §7.4.

## 11. Plan por fases (para Claude Code)
1. **Fase 0 – Esqueleto**: CMake, toolchain ARM, CI, GoogleTest, formato/linters.
2. **Fase 1 – Puente RT↔Web**: SPSC + seqlock en shm, con tests exhaustivos y TSan. Simulador del lado RT.
3. **Fase 2 – Servidor + API mínima**: `IHttpServer`, adaptador cpp-httplib, endpoints de estado/config, front mínimo estático.
4. **Fase 3 – Perfiles y límites**: carga de config, perfiles, unidades systemd/cgroups, límites de conexiones/tasa.
5. **Fase 4 – WebSocket/telemetría** con tasa limitada y backpressure.
6. **Fase 5 – Spike comparativo** (cpp-httplib vs Mongoose) con métricas de huella y latencia.
7. **Fase 6 – Seguridad** (TLS, auth, hardening) y documentación de despliegue.
8. **Fase 7 – Validación RT** en hardware real y documentación de resultados.

## 12. Decisiones abiertas / preguntas para cuando haya hardware
- SoC, nº de cores, RAM, flash, y si el kernel del BSP soporta PREEMPT_RT (¿ARM32 o ARM64?).
- Plazo/jitter máximos exigidos por los procesos RT y su frecuencia.
- Volumen de telemetría (variables, Hz, nº de clientes simultáneos).
- ¿Red local aislada o accesible desde otras redes? ¿Proxy/VPN disponible?
- ¿Licencia del proyecto? (condiciona la elección de Mongoose si el código se distribuye).
- ¿El front será React/Vite o algo más ligero (HTML + JS vanilla / Preact) para minimizar flash y CPU del cliente?

## 13. Repositorio

- **Nombre definitivo: `webhmi-arm-rt`** (disponibilidad comprobada por el autor en GitHub). El aspecto RT es el diferencial del proyecto y se refleja en el sufijo `-rt` del nombre, en la descripción y en los topics.
- **Descripción (EN, ≤350 caracteres):**
  `Embedded web HMI for ARM Linux devices, served by a lightweight C++ server that coexists with real-time workloads. Configurable resource profiles, lock-free RT↔web bridge, PREEMPT_RT-aware, with unit tests and ARM cross-compilation.`
- **Topics de GitHub (sugeridos):**
  `embedded`, `embedded-linux`, `arm`, `cpp`, `cpp17`, `hmi`, `web-hmi`, `real-time`, `preempt-rt`, `rtos-alternative`, `webserver`, `websocket`, `rest-api`, `lock-free`, `iot`, `industrial`, `cross-compilation`, `cmake`, `googletest`, `systemd`
  (máximo 20 en GitHub; en minúsculas y con guiones. Quitar `cpp17` o `rtos-alternative` si se prefiere un conjunto más corto.)

## 14. Fuentes consultadas
- PREEMPT_RT fusionado en Linux 6.12 (x86, x86_64, RISC-V, ARM64): https://www.phoronix.com/news/Linux-6.12-Does-Real-Time
- Evaluación industrial de PREEMPT_RT (soft RT, no apto para seguridad crítica): https://industrialmonitordirect.com/blogs/knowledgebase/preempt-rt-linux-612-real-time-kernel-industrial-application-guide
- Documentación del kernel, CPU Isolation (nohz_full, irqaffinity, isolcpus, cpuset aislado, mlock): https://kernelsources.org/source/xref/linux/Documentation/admin-guide/cpu-isolation.rst
- Mongoose (núcleo monohilo asíncrono, huella reducida): https://git.nexlab.net/esp/mongoose/tree/8927c9d22b3ff9b9bdadabde18b1eb808a4cec16
- cpp-httplib (header-only, MIT, pool de hilos configurable): https://github.com/omjego/cpp-httplib
