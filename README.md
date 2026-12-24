<div align="center">

<img src="docs/banner.png" alt="BT4 Overdrive" width="720">

# BT4 Overdrive

### Dragon Ball Z: Budokai Tenkaichi 4, como juego **nativo** de Wii U

**Creado por dotnginx**

[![Descargar](https://img.shields.io/github/v/release/Dotngnix/BT4-Overdrive?include_prereleases&label=Descargar&style=for-the-badge&color=f5a623)](../../releases)
[![Wii U](https://img.shields.io/badge/Wii%20U-Aroma-009ac7?style=for-the-badge)](#-qué-necesitas)
[![Windows | Linux](https://img.shields.io/badge/Instalador-Windows%20%7C%20Linux-5c6bc0?style=for-the-badge)](#-instalación-paso-a-paso)

☕ **[Invítame a un café](https://paypal.me/dotngnix)** si te gusta el proyecto

</div>

---

## ✨ Qué es

**No es un emulador.** BT4 Overdrive es Budokai Tenkaichi 4 compilado como programa propio de la
Wii U, a partir de la decompilación en C del juego.

| | |
|---|---|
| 📺 **Imagen** | Sale a la resolución de la tele (1080p), con pantalla ancha |
| 🔤 **HUD moderno** | Barras, contadores y textos nítidos, dibujados a resolución completa |
| 🧭 **Menús nuevos** | Menú principal y submenús (Duelo, Historia Dragón, Gira Mundial, Opciones…) rediseñados, nítidos y más fluidos. Puedes volver a los originales |
| 🎮 **GamePad** | Se juega con el mando de la Wii U y los avisos muestran **sus botones** (A, B, X, Y, L, R, ZL, ZR); el botón HOME funciona |
| ⚙️ **Opciones** | **+ y −** a la vez: contador de FPS, interfaz nueva o clásica, 6 estilos de barras de pelea, resolución, mods y «Desbloquear todo». Se guardan solas |
| 🎥 **Mods y cámara** | Los mods Lua del port de PC: cámara con distancia, altura y zoom, lista de técnicas y aspecto anime. Los tuyos van en `bt4/mods` de la SD |
| 🥋 **Selección de personaje** | Rediseñada, a 60 imágenes por segundo |
| ⚡ **Rendimiento** | 30 imágenes por segundo en las peleas de historia medidas a la resolución normal, con bajadas al cargar entre peleas |

> [!IMPORTANT]
> **Este proyecto no trae el juego.** Necesitas **tu propia copia** del disco de PS2. El instalador la
> convierte en tu PC. No compartas los archivos que genera.

---

## 📋 Qué necesitas

- ✅ Una **Wii U con [Aroma](https://aroma.foryour.cafe/)** (el entorno homebrew).
- ✅ Una **tarjeta SD** de 16 GB o más, en formato FAT32.
- ✅ Tu **ISO** de *Dragon Ball Z: Budokai Tenkaichi 4*, versión **B14 Rev2 LATINO** (SLUS-21978).
- ✅ Un PC con **Windows** o **Linux**.

No hace falta instalar nada más: ni Python, ni 7-Zip, ni emuladores.

---

<a name="-instalación-en-5-pasos"></a>

## 🚀 Instalación paso a paso

> [!TIP]
> **¿Ya tenías una versión anterior?** No repitas todo: abre la carpeta `files` del ZIP nuevo, copia lo que hay
> **adentro** (`bt4` y `wiiu`) a la raíz de la SD y acepta reemplazar. Tus partidas y los datos del juego no se tocan.

### 1. Descarga el ZIP

👉 **[Abrir la página de descargas](../../releases)** y elige el de tu PC: **windows** o **linux**. Los «Source code» no sirven para jugar.

<img src="docs/guia/1-descargar.png" alt="Paso 1: en Assets, descarga el ZIP que dice windows o linux" width="760">

### 2. Descomprime todo el ZIP

<img src="docs/guia/2-descomprimir.png" alt="Paso 2: clic derecho, Extraer todo; tienen que quedar files, LEEME.txt y bt4ov-installer.exe" width="760">

### 3. Conecta la SD y abre el instalador

<img src="docs/guia/3-abrir.png" alt="Paso 3: doble clic en bt4ov-installer.exe; si Windows avisa, Más información y Ejecutar de todas formas" width="760">

> 🐧 En **Linux**: abre `bt4ov-installer`. Los pasos que siguen son los mismos.

### 4. Elige tu ISO

<img src="docs/guia/4-elegir-iso.png" alt="Paso 4: elige tu ISO B14 Rev2 LATINO y pulsa Abrir" width="760">

### 5. Elige la tarjeta SD

<img src="docs/guia/5-elegir-sd.png" alt="Paso 5: elige la tarjeta SD y pulsa Aceptar" width="760">

### 6. Espera hasta que diga «Listo»

<img src="docs/guia/6-esperar.png" alt="Paso 6: espera al mensaje Listo" width="760">

### 7. Revisa la SD y a jugar 🎉

<img src="docs/guia/7-jugar.png" alt="Paso 7: en la SD tienen que verse las carpetas bt4 y wiiu; abre BT4 Overdrive en la Wii U" width="760">

<sub>Las ventanas pueden verse un poco distintas según tu versión de Windows.</sub>

<details>
<summary><b>⌨️ Otras formas de usar el instalador</b></summary>

También puedes **arrastrar la ISO** encima del instalador, o usarlo desde la terminal:
```
bt4ov-installer  /ruta/al/juego.iso  /ruta/a/la/SD
```
Si eliges una carpeta en vez de la SD, copia después **todo** su contenido a la raíz de la tarjeta.

</details>

<details>
<summary><b>📁 Cómo queda la tarjeta SD</b></summary>

```
SD:/
├── wiiu/apps/bt4/bt4_wiiu.wuhb      ← el juego
└── bt4/
    ├── gamedata/                    ← datos sacados de tu ISO (~5 GB)
    ├── fonts/  tbo/  translations/  ← recursos del port
    └── saves/                       ← tus partidas
```

</details>

---

## 🎮 Controles

| Botón | Acción |
|---|---|
| GamePad | Se juega igual que con el mando de PS2 |
| **B** / **X** (menús nuevos) | Aceptar / Volver |
| **HOME** | Menú HOME de la consola: desde ahí vuelves al juego o lo cierras |

---

## 🛠️ Si algo no funciona

<details>
<summary><b>«Esta ISO no es la versión soportada»</b></summary>

Solo funciona la **B14 Rev2 LATINO** (SLUS-21978). Otras versiones o regiones no sirven.
Si tu imagen es `.chd`, `.cso`, `.7z` o `.zip`, conviértela o descomprímela a `.iso` primero.
</details>

<details>
<summary><b>«No se pudo escribir»</b></summary>

Revisa que la SD tenga **unos 6 GB libres** y que no esté bloqueada (la pestañita del lateral).
</details>

<details>
<summary><b>Pantalla negra al abrir el juego</b></summary>

La carpeta `bt4` tiene que estar en la **raíz** de la SD: `SD:/bt4/gamedata`, no `SD:/algo/bt4/gamedata`.
</details>

<details>
<summary><b>La consola se queda pegada</b></summary>

Mantén pulsado el botón de encendido unos segundos y vuelve a encenderla. Si te pasa seguido,
abre un [issue](../../issues) contando en qué momento ocurre.
</details>

---

## 📈 Estado

- ✅ Se juega en la **Wii U real**: menús, peleas, modo historia, HOME y salida.
- ⚡ 27,9 imágenes/s de media en tres peleas del modo historia seguidas, contando las cargas entre ellas; dentro de las peleas, 30. Al 125 % de resolución, 26,5; al 150 %, 23.
- 🧭 Menús nuevos: el menú principal pasa de ~31 a ~43 imágenes/s y el de Duelo de ~28 a ~45 en la consola.
- 🚧 Las peleas de **Tag Team** (2 contra 2) subieron de 15 a 21 imágenes/s en la pelea medida; algunos escenarios grandes también bajan. Se sigue optimizando.
- 💿 Solo la versión **B14 Rev2 LATINO** del disco.

---

## ☕ Apoya el proyecto

Si BT4 Overdrive te gusta y quieres que siga mejorando:

<div align="center">

### [☕ Invítame a un café](https://paypal.me/dotngnix)

</div>

---

## 👩‍💻 Para desarrolladores

| Carpeta | Qué es | Licencia |
|---|---|---|
| [`installer/`](installer) | El instalador (C++17, un solo archivo, sin dependencias) | Apache-2.0 |
| [`engine/`](engine) | Código fuente del motor para Wii U: parches a la decompilación, backend GX2, sonido, mandos y build | AGPL-3.0 |
| [`release/`](release) | Script que arma los ZIP del release | Apache-2.0 |

```bash
installer/build.sh            # Linux   -> installer/build/bt4ov-installer
installer/build.sh windows    # Windows -> installer/build/bt4ov-installer.exe  (desde Linux, con zig)
```

Para compilar el motor, ver [engine/README.md](engine/README.md).

---

## 🙏 Créditos

- **Port a Wii U:** dotnginx
- [**DBZ-BT4-Tag-Team-Decomp**](https://github.com/NauTaro/DBZ-BT4-Tag-Team-Decomp) (AGPL-3.0): la decompilación
  del juego en la que se basa el motor.
- [PS2Recomp](https://github.com/ran-j/PS2Recomp), [devkitPro / WUT](https://devkitpro.org), CafeGLSL.
- Fuentes Anton, Fira Sans y DejaVu (licencias libres; ver `bt4/licenses` en el paquete).

## 📜 Licencia

El instalador es **Apache-2.0** ([LICENSE](LICENSE)). El motor (`engine/`) es **AGPL-3.0**
([engine/LICENSE](engine/LICENSE)), igual que la decompilación de la que deriva.

<sub>Dragon Ball y Budokai Tenkaichi son marcas de sus respectivos dueños. Este proyecto no está afiliado a
ellos ni contiene material del juego. Usa solo copias del juego que te pertenecen.</sub>

---

<details>
<summary><b>🇬🇧 English</b></summary>

**BT4 Overdrive** is a native Wii U port of *Dragon Ball Z: Budokai Tenkaichi 4*, built from the game's C
decompilation, by **dotnginx**. This repository contains no game data: the installer (Windows and Linux, no
other tools needed) reads **your own** PS2 disc image (B14 Rev2 LATINO, SLUS-21978) and writes the files for the
Wii U's SD card.

1. Download the ZIP for your system from [Releases](../../releases) and unzip it.
2. Run `bt4ov-installer` (`.exe` on Windows), pick your ISO, then your SD card.
3. Put the card in a Wii U with Aroma and open **BT4 Overdrive**.

Like it? ☕ [Buy me a coffee](https://paypal.me/dotngnix).
The installer is Apache-2.0; the engine's source (`engine/`) is AGPL-3.0.

</details>
