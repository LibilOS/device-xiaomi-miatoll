# LibilOS: Xiaomi Redmi Note 9 Pro (`miatoll`)

Lo que depende de este teléfono. Probado solo en `joyeuse` con panel Huaxing.

- `motor/`: controlador propio del motor de vibración AW8624. Paquete `libilos-motor`, atado al kernel 7.3.11-libilos.
- `equipo/`: sonido (UCM), arranque y servicios del equipo. Paquete `libilos-miatoll`.
- `desarrollo/`: red por USB, SSH con llave y primera contraseña de administrador. Paquete `libilos-desarrollo`.
- `pruebas/motor.py`: mide con el micrófono si el motor vibra, sin guardar audio.

El firmware no está aquí: se extrae del propio teléfono y no se publica.

Construir: `build/image/paquete.sh device/xiaomi/miatoll`. Licencia: GPL-2.0-only.
