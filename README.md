# Bogotá Voxel · Ciudad 32 en pruebas

Proyecto editable para Windows x64 y Unreal Engine 5.8. Abre BogotaVoxel.uproject desde el directorio donde clonaste este repositorio. El proyecto admite rutas distintas y no requiere una carpeta de escritorio concreta.

Los plugins de la ciudad, el teléfono y el juego contienen C++. Instala las herramientas de desarrollo de juegos con C++ de Visual Studio 2022 y el SDK de Windows para reconstruir módulos con Unreal. El mapa de pruebas es /Game/Maps/Bogota_Repartos20. El mapa para abrir en el editor está configurado en Config/DefaultEngine.ini.

En TransMilenio, camina hacia la puerta abierta y usa E o el botón inferior del mando para bajar en la parada que elijas. Los cambios de Ciudad 32 están en prueba manual. Consulta [los contratos de simulación](Docs/ContratosCiudad.md). Los informes de octubre son históricos.

## Carpetas

- `Content/World/BlueprintWorld`: ciudad, clima, tráfico, peatones, servicios y modo de juego.
- `Content/Delivery/BlueprintGameplay`: jugador, vehículos, pedidos, progresión, celular y garaje.
- `Content/Delivery/BlueprintSchema`: estructuras, enumeraciones y partida guardada.
- `Content/Crowd` y `Content/Traffic`: modelos, materiales y animaciones.
- `Config`: controles, navegación y presentación.

Los recursos antiguos que dependían del código retirado se conservan fuera del proyecto, en la carpeta de recuperación de la entrega. No son necesarios para jugar.

## Controles

| Acción | Tecla |
|---|---|
| Moverse / conducir | WASD |
| Mirar y dirigir | Ratón |
| Abrir o cerrar celular | TAB |
| Interactuar / recoger | E |
| Subir o bajar del vehículo cercano | F |
| Impulso | SHIFT |
| Saltar / frenar | Espacio |
| Pausar / continuar | ESC |

Selecciona un pedido en el celular antes de recogerlo. El taller muestra la progresión y el garaje dentro del formato vertical del teléfono.

## Claves de pruebas

Escribe las claves directamente durante Play, con el celular cerrado:

- **ESOYAM**: modo desarrollador.
- **CARRO**: habilitar la interacción de prueba con carros; usa **F** para entrar o salir con su transición.
- **MORADO**: crear el TransMilenio morado.
- **LLUVIZNA**, **LLUVIA**, **GRANIZO**, **TORMENTA**, **SOLEADO**: forzar un estado del clima.
- **CICLO**: regresar al clima automático.

## Editar

Consulta [BLUEPRINTS.md](Docs/BLUEPRINTS.md). La rama de desarrollo es [test](https://github.com/Cristian0327/RappiJuego1/tree/test). El ejecutable portátil y las partidas se mantienen fuera del repositorio.
