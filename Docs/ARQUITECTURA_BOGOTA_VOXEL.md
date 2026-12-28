# Bogotá Voxel · Informe de arquitectura del juego

**Corte del informe** · 7 de diciembre de 2026, Bogotá  
**Proyecto** · `BogotaVoxel.uproject` en Unreal Engine 5.8  
**Nivel de inicio** · `/Game/Maps/Bogota_Juego_Final`

Bogotá Voxel combina un personaje de reparto, un marketplace dentro del celular y una ciudad que simula carros, buses, peatones y clima. Los Blueprints definen las clases, sus componentes, las reglas de reparto y gran parte de las interacciones. Dos plugins propios complementan esa lógica. `BogotaRuntime` resuelve tareas de simulación y consultas espaciales. `BogotaPhonePreview` conecta el estado de juego con la interfaz actual, por medio de Slate y del widget UMG que conserva el proyecto.

El inventario de Unreal contó **2.168 recursos registrados en `/Game`** y **1.923 actores colocados de 65 clases** en el nivel de inicio. El registro incluye 387 Blueprints, 12 Animation Blueprints y 6 Widget Blueprints. El directorio incluye mapas de prueba y versiones de trabajo. Durante el juego se crean actores adicionales, entre ellos los vehículos de tráfico. El recuento de actores colocados corresponde al mapa abierto en el editor antes de ejecutar `BeginPlay`. [Inventario del mapa y dependencias](../Saved/TrafficCompile/arquitectura-inventario-1206.json)

## Actualización de tráfico y NPC

AvenidaServicio1207 completa los siete criterios funcionales acordados. En 7200 s simulados a 30 FPS, las pausas máximas de 30 ida, 30 vuelta, 31 ida y 31 vuelta fueron 75, 145, 65 y 70 s frente a 80, 95, 80 y 70 s de la compilación anterior, con un límite de 168 s. TransMilenio hizo 17 visitas naturales en las 11 estaciones frente a seis visitas, y los 33 pasajeros cuyo abordaje se canceló regresaron al andén. Se registraron 32 589 cruces peatonales y cero discrepancias en 110 127 comprobaciones de luces. A 15 FPS simulados, el peatón que se detenía en el cruce 101 completó 11 cruces en la prueba de 550 s. La observación más larga en el borde de una acera fue de 145 s. [Prueba de dos horas simuladas](../Saved/TrafficCompile/cierre-servicio-oeste-1207.log) · [Prueba a 15 FPS](../Saved/TrafficCompile/cierre-servicio-oeste-15fps-1207.log) · [Guía de continuidad](../../CONTINUAR_BOGOTA_VOXEL.md)

## 1. Cómo empieza una partida

1. El lanzador normal usa el ejecutable de Windows AvenidaServicio1207 con las reglas de simulación de la avenida. Los accesos de tráfico cargan el mismo programa en modo silencioso con perfiles de prueba. El ejecutable carga `Bogota_Juego_Final` y aplica `BP_BlueprintGameMode`. El nivel editable y la copia cocinada tienen archivos propios.
2. `BP_BlueprintGameMode`, derivado de `GameModeBase`, selecciona el personaje jugable `BP_BlueprintRider` y el HUD `BP_BlueprintHUD`. El nivel tiene dos actores `PlayerStart`. La elección y posesión del personaje pasan por el ciclo normal de Unreal.
3. Los actores que ya están en el mapa arrancan con sus eventos. Entre ellos se encuentran `BP_RecoveryCity`, `BP_WorldState`, `BP_WorldPresentation`, `BP_TrafficManager`, `BP_CrowdManager`, las estaciones, las tiendas y los sistemas de navegación.
4. El plugin del celular espera un `PlayerController`, un personaje y su componente `Delivery` válidos. Entonces muestra el menú inicial. `BP_StartupPreparation` y `WBP_StartupLoading` intervienen en la transición hacia la ciudad. El modo `-BogotaTrafficPreview` entra directamente al mundo para observar la simulación con un perfil de prueba.
5. Al jugar, el personaje recibe las entradas y deriva la acción al sistema que corresponde. Caminar usa el movimiento del personaje. El reparto usa `BPC_DeliveryDataCore`. La interacción vial usa `BP_RoadInteraction` y las reglas de proximidad del transporte.

[Proyecto y plugins](../BogotaVoxel.uproject) · [Configuración del mapa](../Config/DefaultEngine.ini) · [Lanzador de juego](../../Jugar_Repartos_Voxel.bat) · [Registro del menú y GameMode](../Saved/TrafficCompile/semaforos-norte-menu-1206.log)

```mermaid
flowchart TD
    Start["Bogota_Juego_Final"] --> GM["BP_BlueprintGameMode"]
    GM --> Rider["BP_BlueprintRider"]
    GM --> HUD["BP_BlueprintHUD"]
    Rider --> Core["BPC_DeliveryDataCore"]
    Core --> Store["BP_DeliveryStore y BP_DeliveryRecipient"]
    Core --> Profile["BP_DeliveryProfile"]
    Core <--> Phone["WBP_BlueprintPhone y BogotaPhonePreview"]
    Start --> State["BP_WorldState"]
    State --> Present["BP_WorldPresentation"]
    Start --> Traffic["BP_TrafficManager"]
    Traffic --> Lanes["BP_TrafficLane y BP_TrafficJunction"]
    Traffic --> Vehicles["BP_TrafficVehicle y sus variantes"]
    Traffic --> Rules["BogotaLaneLibrary"]
    Rules <--> Walk["BP_CrosswalkCitizen y señales"]
    Vehicles --> Transit["Estaciones, puertas y pasajeros"]
```

## 2. Cómo se conectan los Blueprints

| Tipo de vínculo | Ejemplo verificado | Qué implica al editar |
|---|---|---|
| Herencia | `BP_Traffic_TransMilenio` deriva de `BP_TrafficVehicle`. `BP_CrosswalkCitizen` y `BP_TaxiPassenger` derivan de `BP_StreetCitizen`. | Una modificación en la clase base puede afectar a todas sus variantes. |
| Clase configurada en otro recurso | `BP_BlueprintGameMode` depende de `BP_BlueprintRider` y `BP_BlueprintHUD`. | Inspeccionar Class Defaults para confirmar el Pawn y HUD que se crearán. |
| Componente y referencias de instancia | `BP_BlueprintRider` expone su componente `Delivery`. Los peatones de cebra tienen vectores en `Route`. Las estaciones llevan `StationId`. | Una instancia colocada puede tener valores distintos a la clase. Abrir el actor en el Outliner y revisar Details. |
| Registro en ejecución | `BP_TrafficManager` empieza con `Lanes` y `Vehicles` vacíos en el editor y los llena al arrancar. `BP_StationPassenger` vincula la estación y un bus durante el servicio. | Ver el actor en ejecución para comprobar quién lo registró y qué referencias recibió. |
| Nodo nativo | El cruce peatonal llama a `SimulateCrosswalk`; hay llamadas a `BogotaRuntime` desde los paquetes del tráfico, la presentación del clima y el celular. | Cambiar una regla nativa requiere compilar el módulo o ejecutable que se va a probar. |
| Reflexión de Unreal | El código de tráfico lee campos de Blueprint como `Lane` y `Distance`. El teléfono busca `Delivery` y ejecuta funciones como `SaveProfile` y `PurchaseUpgrade` mediante `FindFunction` y `ProcessEvent`. | Revisar las búsquedas nativas antes de renombrar una variable o cambiar una firma visual. |
| Recursos de datos | `BPC_DeliveryDataCore` usa `ST_DeliveryOrder`, `ST_ActiveDelivery`, `E_DeliveryState` y tablas de su esquema. `BP_DeliveryStore` usa `DT_StoreThemes`. | Ajustar catálogos, temas y configuraciones en las tablas cuando el dato ya esté expuesto allí. |

Las rutas `/Game/...` corresponden a `RappiJuego1/Content`; el sufijo `_C` identifica la clase generada. Reference Viewer muestra dependencias de paquetes. Una búsqueda por clase, etiqueta o nombre de campo hecha durante el juego también puede conectar objetos sin dejar una referencia directa entre los dos paquetes. [Inventario de dependencias](../Saved/TrafficCompile/arquitectura-inventario-1206.json) · [API Blueprint de BogotaRuntime](../Plugins/BogotaRuntime/Source/BogotaRuntime/Public/BogotaLaneLibrary.h)

## 3. Jugador, entrada, cámara y vehículos propios

| Blueprint o sistema | Responsabilidad |
|---|---|
| `/Game/Delivery/BlueprintGameplay/Player/BP_BlueprintRider` | Personaje, cápsula, movimiento, entrada, cámara, montar y desmontar. Sus grafos incluyen `MoveForward`, `UpdateCameraRig`, `BeginTwoWheelTransition`, `FindDismountLocation` y `RequestDeliveryVehicle`. |
| `BP_BlueprintRiderAnimationCoordinator`, `BPC_VehicleArt` | Enlazan el estado del personaje y del vehículo con poses, modelos y partes visibles. Los modelos esqueléticos y las secuencias de animación son recursos aparte. |
| `BP_StarterBicycle`, `BP_DeliveryTwoWheeler` | Representan la bicicleta inicial y los vehículos propios colocados en la ciudad. `BPC_DeliveryDataCore` aporta propiedad, tipo, modelo, pintura, mejoras y datos de impulso. |
| `BP_RoadInteraction` | Maneja la interacción vial del jugador con coches del tráfico. Busca proximidad y coordina el acceso o la salida con el personaje y el vehículo. |
| `UBogotaTwoWheelHandling` | Subsistema de mundo que retoca dirección, postura sobre la bicicleta o moto, derrape y estamina a pie. Interviene después de leer el estado real del personaje y su movimiento. |

La entrada configurada incluye WASD, ratón, mando, E para acción de teclado, Tab para celular, F para montar y Esc para pausa. Según el estado, la acción se aplica al pedido, a un vehículo o al transporte. El celular intercepta entradas cuando está visible y el componente expone información que permite al personaje suspender su movimiento. La cámara toma decisiones de punto de vista distintas al caminar, montar y viajar en bus. Una salida de dos ruedas necesita espacio comprobado para la cápsula del personaje. [Configuración de entrada](../Config/DefaultInput.ini) · [Auditoría de grafos del Rider](../Continuacion/Trabajo_PC_Portatil_20261026/AdversarialQA_20261026/BP_BlueprintRider_audit.json) · [Control nativo de dos ruedas](../Plugins/BogotaRuntime/Source/BogotaRuntime/Private/BogotaTwoWheelHandling.cpp)

## 4. Repartos, tiendas, economía y progresión

`/Game/Delivery/BlueprintGameplay/BPC_DeliveryDataCore` es el componente que concentra ofertas, pedidos activos, selección, saldo, compras y progreso. El celular y el HUD leen el componente. `BP_ResidentialRouteAssembler` aporta destinos residenciales; `BP_DeliveryStore` aporta el comercio, su acceso, interior, productos, caja y empleados. `BP_DeliveryRecipient` representa a la persona que recibe el pedido.

| Tramo | Cómo se desarrolla |
|---|---|
| Oferta | `UpdateMarketplace`, `GenerateOffer` y `CullExpiredOffers` actualizan el mercado. El pedido relaciona comercio y destino, registra un identificador y tiene distancia y recompensa. |
| Aceptación y capacidad | `SelectOffer`, `BeginAction`, `AdvanceHeldAction` y `AcceptOffer` operan sobre la oferta seleccionada. `CargoCapacity` relaciona el número de encargos que se pueden llevar con el vehículo y las mejoras de carga. `SelectActiveOrder` cambia el pedido que guía al jugador. |
| Recogida | El componente obtiene el comercio del pedido. `PresentOrder` en el local y `ProductPosition` ubican los productos. `ShopCollect`, `ShopReady` y `CollectOrder` actualizan la recogida. `CheckoutPosition` da la ubicación de caja. |
| Entrega | `SpawnOrderRecipient` coloca al destinatario. `GetOrderTarget` cambia el objetivo del mapa según la etapa. `CompleteOrder` cierra la entrega y actualiza el saldo. |
| Temporizador | `TrackOrderTimers` en el plugin del teléfono mantiene un reloj por pedido activo, indexado por GUID. Su límite depende de distancia y tipo de encargo. El HUD muestra tiempo y pago. |
| Taller | `PurchaseUpgrade`, `BuyVehicle`, `EquipVehicle` y `PaintVehicle` cambian el perfil. `RebuildStats` recompone estadísticas como velocidad e impulso. `BP_BlueprintGaragePreview` aporta la vista del garaje. |

El nivel contiene 20 actores `BP_DeliveryStore`. El detalle visual del comercio combina malla de fachada, interior, productos, dependientes y clientes. `BogotaShopVisitors.cpp` registra tiendas y maneja parte de la circulación de visitantes. Los visitantes ambientales y el destinatario de un pedido tienen responsabilidades distintas, incluso si comparten mallas o animaciones. [Auditoría del componente de reparto](../Continuacion/Trabajo/map_adaptation_v2/BPC_DeliveryDataCore_audit.json) · [Auditoría del comercio](../Continuacion/Trabajo/map_adaptation_v2/BP_DeliveryStore_audit.json) · [Visitantes de tiendas](../Plugins/BogotaRuntime/Source/BogotaRuntime/Private/BogotaShopVisitors.cpp)

## 5. Celular, mapa, tutorial y guardado

- **Celular y HUD.** `WBP_BlueprintPhone` es el widget UMG, con navegación, tarjetas, catálogo y vistas de mapa. `BogotaPhonePreview.cpp` registra un procesador de entrada de Slate que encuentra el widget, usa el componente de reparto y superpone la interfaz vigente. También dibuja el HUD de ruta, capa de pausa, menú y elementos del tutorial de Valeria.
- **Mapa y ruta.** `BP_MapNavigation`, `BP_RoadNavigation` y el overlay de navegación entregan geometría y coordenadas al mapa. El teléfono proyecta la posición del Pawn, marcador personal, destino del pedido y, cuando aplica, un vehículo estacionado. Los cálculos de proyección se encuentran también en `BogotaLaneLibrary`.
- **Apps.** Las páginas actuales incluyen pedidos, taller, servicios, estadísticas y música. Rumbafy abre pistas del directorio de recursos del plugin por FMOD y maneja reproducción, pausa, repetición y volumen. La app de servicios comparte estado con el perfil y el subsistema de rescate.
- **Guardado.** `BP_DeliveryProfile` deriva de `SaveGame`. `BPC_DeliveryDataCore` llama a `SaveProfile` y `LoadProfile`. El plugin nativo añade estado de sesión como posición, dirección de cámara, hora y vehículo aparcado. Al guardar a bordo se usa un punto del andén, y al cargar se desvincula al jugador del bus antes de restaurar su posición.
- **Perfiles.** El acceso normal se abre con el perfil habitual. Las pruebas de tráfico reciben un `UserDir` propio; la validación del guardado usó una ranura aislada.

[Widget y grafos de teléfono](../Continuacion/Trabajo_PC_Portatil_20261026/AdversarialQA_20261026/WBP_BlueprintPhone_audit.json) · [Interfaz nativa](../Plugins/BogotaPhonePreview/Source/BogotaPhonePreview/Private/BogotaPhonePreview.cpp) · [Prueba de guardar en el TransMilenio](../Saved/TrafficCompile/cuatro-cebras-guardado-1206.log)



## 6. Tráfico, semáforos y cruces

| Actor o clase | Papel en la circulación |
|---|---|
| `/Game/World/BlueprintWorld/Traffic/BP_TrafficManager` | Crea rutas, coches y cruces lógicos, mantiene `Lanes`, `Vehicles` y los datos de acceso. Sus grafos incluyen `CreateTraffic`, `CreateJunctions`, `SimulateFixedStep` y `RenderTraffic`. |
| `BP_TrafficLane` y `BP_TrafficLane_0` a `_29` | Representan las rutas como splines. Cada vehículo conserva su carril y una distancia a lo largo de la curva, y compara posiciones en esa coordenada longitudinal. |
| `BP_TrafficVehicle` y sus variantes | Base para carros particulares, taxis y TransMilenio. Las clases variantes aportan mallas, dimensiones, puertas y tipos de servicio. |
| `BP_TrafficJunction`, `BP_TrafficCell` | Asocian movimientos de cruce y organizan consultas de tráfico cercano. Los detectores comprueban dónde empieza una fila y si el primer vehículo puede avanzar. |
| `/Game/World/BogotaUrban/BP_BogotaSignal` | Actor visual del poste y las cinco caras. En ejecución la lógica enlaza las caras con el acceso y su movimiento. |
| `BP_BogotaServiceSignals`, `BP_ServiceSensorDirector` | Integran vehículos de servicio con las señales y los sensores de la red. El mapa contiene una instancia de cada uno. |

La simulación toma la velocidad deseada y reduce el desplazamiento si hay semáforo, peatón, jugador, otro carro o espacio insuficiente. `ClampRouteStep` barre la envolvente del vehículo sobre la trayectoria, con comprobaciones adicionales para incorporaciones y entradas de intersección. Las reservas dan tiempo para que el vehículo libere el espacio que va a ocupar. La configuración actual de la avenida activa reservas para varios conflictos entre rutas que se cruzan físicamente. La prueba al jugar vigila el frenado y la reanudación, además del número de pasos por sentido.

El reloj nativo asigna ventanas a cada cruce y los detectores eligen movimientos compatibles según demanda, espera, fila y salida. Con las correcciones de la avenida, los accesos 73 y 74 comparten la ventana de tráfico y la fase peatonal. Cada intersección conserva su selección local de movimientos compatibles. La regla de mantener libre la cebra calcula qué splines atraviesan la franja e impide que un vehículo entre cuando su carrocería completa no cabe después del paso. El lanzador normal activa esa regla en los pasos norte, noreste, sureste y centro.

Se movieron dos postes que ocupaban la calzada a pavimento identificado como andén. El poste 79 conservó su vínculo al acceso 329 y el 90 al 98. `Bogota_Juego_Final.umap` tiene las posiciones guardadas. El ejecutable también comprueba la superficie al cargar. Una luz visible en verde es un dato diferente de que exista espacio real para avanzar; ambos se verifican en la auditoría. [Auditoría de BP_TrafficManager](../Continuacion/Trabajo_PC_Portatil_20261026/AdversarialQA_20261026/BP_TrafficManager_audit.json) · [Simulación y señales](../Plugins/BogotaRuntime/Source/BogotaRuntime/Private/BogotaLaneLibrary.cpp) · [Guía de continuidad](../../CONTINUAR_BOGOTA_VOXEL.md) · [Ensayo comparativo de la compilación activa](../Saved/TrafficCompile/resistencia-cuatro-cebras-1206.json)

## 7. Peatones en aceras, cebras y comercios

- **Aceras y población.** `BP_CrowdManager` agrupa la población. `BP_StreetCitizen`, `BP_StreetAIController`, las áreas de navegación y el filtro de acera componen la base de navegación. El mapa tiene un `NavMeshBoundsVolume` y un actor `RecastNavMesh`. La configuración efectiva de Recast usa generación dinámica y el proyecto habilita el uso de invocadores. `BP_CrowdVisibility` y `BP_CrowdFarBudget` administran parte del coste a distancia.
- **Cruces.** Los 183 `BP_CrosswalkCitizen` del nivel usan rutas de puntos. Al llegar al bordillo, `SimulateCrosswalk` calcula qué fases controlan el tramo y comprueba la trayectoria inmediata. Cuando puede avanzar, el peatón publica una solicitud de paso que los vehículos consultan. Durante el cruce conserva prioridad y puede tomar un desvío corto dentro de la franja si la carrocería de un vehículo quieto le corta el paso. El ajuste de aceras valida el pavimento al volver a la acera.
- **Superficie y colisión.** El código consulta el suelo mediante trazas y reconoce determinadas mallas de pavimento. La altura del personaje y el nivel de un obstáculo también importan. El `BlockAll` verificado en las mallas principales de andén y calzada determina parte de la interacción física; el nombre o material visual es insuficiente por sí solo.
- **Variantes.** Los peatones de calle, viajeros del TransMilenio, pasajeros de taxi, visitantes de locales y destinatarios de pedidos siguen ciclos distintos. Los recursos de esqueleto, poses y animaciones determinan cómo presentan cada estado. `BP_NpcFacingCoordinator` participa en la orientación de personajes del escenario.

[Reglas de cruce y consultas de pavimento](../Plugins/BogotaRuntime/Source/BogotaRuntime/Private/BogotaLaneLibrary.cpp) · [Inventario del mapa](../Saved/TrafficCompile/arquitectura-inventario-1206.json) · [Configuración de navegación](../Config/DefaultEngine.ini)

## 8. TransMilenio y taxi

El nivel tiene **11 estaciones y 44 actores de pasajeros de estación** colocados. Diez estaciones son `BP_BogotaTransmiStation`; la estación 3 usa `BP_BogotaTransmiStation_CompactR4`. Los IDs de estación registrados van de 0 a 10 y el rótulo visible empieza en 1. Un bus ambiental usa `BP_Traffic_TransMilenio`, que hereda el desplazamiento de `BP_TrafficVehicle` y referencia el esqueleto `SK_TransMilenio`. El registro natural de arranque muestra seis buses asignados al carril 6 en la compilación probada.

1. El bus sigue la spline y comprueba su parada. Al llegar, frena y abre el acceso. El `StationId` permite identificar el andén correcto y coordinar a los pasajeros.
2. `BP_StationPassenger` se vincula con un bus disponible y avanza de la espera al abordaje. `BP_TransitPassengerVisual` y las clases de presentación del transporte muestran al pasajero acercándose o situado en el bus.
3. Si se interrumpe la subida, la recuperación nativa libera la puerta y devuelve al personaje al punto de espera de la estación actual. El cálculo limita el recorrido a la zona del andén y admite unos segundos adicionales si el pasajero está progresando.
4. En el viaje del jugador, E o A cerca de una puerta habilitada activa el abordaje. El personaje queda acoplado al bus, con cámara de seguimiento. Una nueva acción solicita la bajada y la lógica restaura la posición y colisión al encontrar un lugar válido en un andén.
5. El ensayo dirigido llevó el servicio a las **11 de 11 paradas**. La prueba de viaje automático registró la subida en el ID 8 y la bajada en el ID 3, separados aproximadamente 515 m en línea recta. El ensayo de guardado comprobó la restauración en el andén.

**Taxi.** Los sedanes y compactos de taxi son variantes del vehículo base. Hay 12 instancias `BP_TaxiPassenger00` a `11` en el nivel. Los pasajeros heredan el comportamiento de calle y se coordinan con el taxi para la aproximación y las puertas. La lógica de taxi tiene su propio ciclo de servicio y se vincula a `BP_CrowdManager` y `BP_TrafficVehicle`. [Dependencias del taxi y del bus](../Saved/TrafficCompile/arquitectura-inventario-1206.json) · [Prueba de estaciones](../Saved/TrafficCompile/cuatro-cebras-estaciones-1206.log) · [Prueba de viaje](../Saved/TrafficCompile/cuatro-cebras-viaje-1206.log)

## 9. Servicios urbanos y encuentros

| Sistema | Actores y comunicación |
|---|---|
| Policía y patrullas | El nivel contiene `BP_PoliceOfficer`, `BP_PoliceRoadPatrol` y `BP_PoliceMotorcycle`. Las patrullas y motos de servicio consultan datos del tráfico; `BP_ServiceTrafficCache` comparte información espacial con los vehículos de servicio. |
| Bicicletas y motos ambientales | `BP_TwoWheelerCitizen`, `BP_CivilMotorcycle` y `BP_NetworkMotorcycles` representan recorridos y población de dos ruedas. Los actores de servicio tienen datos de movimiento propios y consultan el espacio frente al tráfico general. |
| Encuentro de robo y rescate | `UBogotaRobbery` observa el estado de reparto y del jugador, activa el encuentro, controla la interacción y resuelve su resultado. El celular consulta el estado del rescate y su pago. Las animaciones y audios del encuentro provienen de recursos del proyecto. |
| Aparición de guías y pose | `BP_DeliveryRouteRecovery`, `BP_PickupGuide`, `BP_VisualGroundAlignment` y coordinadores de animación enlazan estado, representación y posicionamiento. El plugin del celular oculta guías antiguas cuando su propia interfaz asume esa indicación. |
| Desarrollo y ajustes | `BP_DeveloperCodes`, `BP_DeveloperTimeCycle` y `BP_GraphicsSettings` conectan funciones de revisión. `WBP_GraphicsSettings` presenta opciones de pantalla. Los ensayos automatizados del tráfico están en `BogotaTrafficInspection.cpp` y se activan por argumentos. |

[Actores colocados](../Saved/TrafficCompile/arquitectura-inventario-1206.json) · [Subsistema de encuentros](../Plugins/BogotaRuntime/Source/BogotaRuntime/Private/BogotaRobbery.cpp) · [Instrumentación de tráfico](../Plugins/BogotaRuntime/Source/BogotaRuntime/Private/BogotaTrafficInspection.cpp)



## 10. Iluminación, hora y clima

`BP_WorldState` mantiene reloj, día, hora, estado del clima e intensidad de lluvia. Sus grafos históricos `AdvanceClock`, `HourForCycle` y `AdvanceDynamicWeather` corresponden a símbolos presentes en el recurso actual. La presentación consulta ese estado y traduce los cambios en luz, cielo, niebla y precipitación. El ciclo de luces de tráfico tiene reglas propias en la biblioteca nativa, con independencia del brillo ambiental.

| Elemento del nivel | Cómo está construido |
|---|---|
| Sol | `BP_WorldPresentation.Sun` es un `DirectionalLightComponent` móvil, con sombras activadas e intensidad inicial 10. La dirección y el color responden a la presentación de hora. |
| Luz ambiente | `Ambient` es un `SkyLightComponent` móvil de intensidad inicial 2,5, con captura de escena. La captura en tiempo real figura desactivada en el componente inspeccionado. |
| Cielo | `Sky` es una esfera que usa `M_BlueprintSky`. El aspecto depende de parámetros como dirección del sol y luna e iluminación de la hora. |
| Niebla, tormenta y lluvia | `Fog` es un `ExponentialHeightFogComponent`. `StormLightning` es otra luz direccional que empieza en cero. `RainMesh` y `HailMesh` son componentes de mallas instanciadas, con 1.800 y 200 instancias configuradas. `UpdatePrecipitationDrops` actualiza las posiciones, consulta altura de suelo y recicla partículas alrededor del observador. |
| Exposición y aspecto | Hay dos `PostProcessVolume` globales. «Aspecto cálido Bogotá» tiene prioridad 500 y aplica exposición manual y bloom 0,15. «Balance de luz Bogota» tiene prioridad 50. Los parámetros que cada volumen sobrescribe se combinan por prioridad. |
| Iluminación local | Hay 968 actores `PointLight` colocados, 847 móviles y 121 estacionarios, sin sombras en esos componentes. También hay 106 `BP_BogotaStreetLight` con su propio componente de luz. Los materiales de ventanas y semáforos aportan emisión visual sin requerir una luz de sombra por cada cara. |

Las intensidades de la tabla son las propiedades del mapa cargado en el editor. Una partida cambia valores por hora, clima y renderización. El proyecto apunta a DX11 por defecto, permite iluminación estática, tiene Nanite y Virtual Shadow Maps deshabilitados y emplea opciones de resolución y streaming para contener el coste. [Inventario de componentes de luz y posproceso](../Saved/TrafficCompile/arquitectura-detalle-1206.json) · [Configuración de render](../Config/DefaultEngine.ini) · [Grafos de hora y clima](../Continuacion/Trabajo_PC_Portatil_20261026/work/pure_world_state_audit.json)

## 11. Objetos, geometría y materiales

| Objeto | Geometría y colocación | Material y comportamiento |
|---|---|---|
| Asfalto y andenes | `BP_RecoveryCity` reúne mallas de ciudad. `SM_Rec_Asphalt` y `SM_Rec_Sidewalks` cubren calzada y andenes con colisión `BlockAll`. | Asfalto con `M_CiudadVertexOpaque`; andén con `M_BogotaLadrillo` y `M_CiudadVertexOpaque` según ranura. El pavimento también interviene en trazas de tráfico y movimiento peatonal. |
| Edificios, plazas y referencias urbanas | `BP_RecoveryCity` agrupa componentes `HierarchicalInstancedStaticMeshComponent`. La plaza central incluye `SM_PlazaBolivar_Referencia`. Decoración y mobiliario también tienen agrupaciones como `BP_FurnitureInstances_Geometry`. | La malla define volumen, posición y ranuras. `M_CiudadVertexOpaque` usa color por vértice. Algunas fachadas añaden un slot `M_BogotaWindowNight` para ventanas nocturnas. Una variación de color de material puede compartirse entre muchas instancias. |
| Estaciones del TransMilenio | `SM_Bogota_EstacionTransmi` y la variante `SM_Bogota_EstacionTransmi_Compacta_PhysicsFixed` son mallas estáticas verificadas. Las paradas además tienen actores Blueprint con ID y lógica de servicio. | `M_BogotaUrban` da el aspecto base y la malla aporta colisión. La zona donde puede apoyarse un pasajero depende de geometría, posición de puerta y comprobación del suelo. |
| Semáforos | Poste y caras son componentes de malla separados. Cada uno puede mostrar el estado que corresponde a la fase del acceso. | `M_BogotaUrban` en el poste; `M_BogotaSignalEmission` en las caras roja, amarilla, verde, peatonal de paso y peatonal de espera. La lógica conmuta visibilidad de las caras. |
| Vehículos | Flota y modelos propios usan mallas y, donde aplica, esqueleto para ruedas, puertas, articulaciones y pose. El bus usa `SK_TransMilenio`. | El bus referencia `M_TrafficVoxelVertex`. En `Traffic/Detailed` hay instancias de pintura, cristal y luminarias. La apariencia y las dimensiones de colisión se comprueban por separado. |
| Personas y comercios | Los rostros, poses, rig, variantes de fachada y mallas de interior usan recursos de `Crowd`, `Traffic/Services`, `Delivery` y `VoxelExplorer`. Los comercios añaden objetos y personajes cuando lo requiere el sistema. | El registro de assets incluye atlas como `T_CrowdPixelAtlas`, `T_ServicePixelAtlas` y `T_TrafficPixelAtlas`. Las fuentes de arte se conservan en `SourceArt`, `Fuentes_Entorno` y `outputs/DeliveryArt`. |

Una modificación del aspecto de todas las aceras empieza en el material asignado. Una modificación del ancho útil de una acera empieza en la geometría y su colisión. Si cambia la continuidad del paso, también se revisan los puntos de la ruta peatonal y el espacio ocupado por postes o vehículos. El inventario de detalle tiene 141 mallas de ejemplo con sus ranuras y perfiles de colisión. [Inventario de materiales y componentes](../Saved/TrafficCompile/arquitectura-detalle-1206.json) · [Fuentes documentadas de suelos](../SourceArt/MapaOriginal/ESTADO_SUELOS_UNIFICADOS.md)

## 12. Audio, rendimiento y verificación

**Audio.** `UBogotaAudioSubsystem` se crea para el mundo de juego. Toma el estado de hora y lluvia, movimiento, ubicación del jugador, tiendas, vehículos y NPC para decidir qué sonidos acompañan cada situación. Ajusta motores con velocidad y posición, reacciones con el estado de interacción, pasos con movimiento y superficie, y ambientes con exposición a lluvia o interiores. Intenta reproducir eventos FMOD para fuentes de tráfico compatibles y dispone de clips Unreal como respaldo. La configuración de Windows incorpora Resonance Audio para espacialización y reverberación de Unreal. [Audio nativo](../Plugins/BogotaRuntime/Source/BogotaRuntime/Private/BogotaAudio.cpp) · [Registro y créditos de audio](CREDITOS_AUDIO.md)

**Rendimiento.** Ciudad y mobiliario aprovechan mallas instanciadas. Hay sistemas de presupuesto para población, servicios, tiendas, escena y navegación. `BP_StartupPreparation` referencia `BP_CityStreaming` y el widget de carga. El código nativo incluye caché de actores por clase, consultas de spline, agrupación espacial y actualización escalonada. En pruebas, la marca `TrafficQA` registra muestras a intervalos de cinco segundos simulados. Las cifras de una simulación con `-nullrhi` sirven para lógica y circulación, y las pruebas renderizadas sirven para comprobar presentación y respuesta del jugador. [API nativa](../Plugins/BogotaRuntime/Source/BogotaRuntime/Public/BogotaLaneLibrary.h) · [Arranque y dependencias](../Saved/TrafficCompile/arquitectura-inventario-1206.json) · [Instrumentación](../Plugins/BogotaRuntime/Source/BogotaRuntime/Private/BogotaTrafficInspection.cpp)

## 13. Dónde localizar cada cambio en Unreal

| Quiero revisar… | Punto de entrada | Comprobación |
|---|---|---|
| Qué aparece al entrar | `Bogota_Juego_Final` → World Settings y Outliner; `BP_BlueprintGameMode` → Class Defaults | Comparar nivel de inicio, Pawn, HUD y actores colocados con el registro de arranque. |
| Una casilla del teléfono o un pedido | `WBP_BlueprintPhone` y `BPC_DeliveryDataCore`; buscar la misma función en `BogotaPhonePreview.cpp` | Seguir el estado del pedido y confirmar qué interfaz lee o modifica el campo. |
| Un NPC que nunca cruza | `BP_CrosswalkCitizen` en el Outliner; revisar `Route`, la cebra y el acceso asociado | Buscar su nombre en `CrosswalkWait`, distinguir espera en acera y dentro de cebra, y localizar el bloqueador físico. |
| Un carro o bus que se queda en una fila | `BP_TrafficManager`, `BP_TrafficLane` y procesamiento nativo de la ruta | Comparar avance por sentido, fase de luz, espacio físico y reservas. Si hay un bus, comprobar también el estado de las puertas y la parada objetivo. |
| Un pasajero inmóvil en el andén | `BP_StationPassenger`, estación y `BP_Traffic_TransMilenio` | Revisar el identificador de estación, la disponibilidad de puerta y los eventos de abordaje, cancelación y retorno. |
| Luz, niebla o lluvia | `BP_WorldState`, `BP_WorldPresentation`, volúmenes de posproceso y `MPC_BogotaWeather` | Contrastar valores de clase e instancia y mirar el efecto a distintas horas. |
| Apariencia, colisión y apoyo | Malla por actor/componente, ranura de material y colisión en Details; fuentes de arte según el objeto | Cambiar la malla o el material correspondiente y confirmar las trazas de suelo en las zonas de interacción. |

**Alcance de la revisión.** Se inspeccionó el nivel activo, sus instancias, los recursos principales y el código local. Los nombres de grafos provienen de auditorías del proyecto y se contrastaron con los recursos o el código cuando tenían un vínculo relevante. El inventario cuenta toda la carpeta de contenido; las tablas se enfocan en los sistemas que participan en la partida principal. Al cargar el mapa, Unreal avisó que un nodo `GetActorOfClass` de `BP_BogotaServiceSignals` tiene su pin de ejecución desconectado y su valor pasará a ser el predeterminado. La advertencia identifica un grafo para revisar; por sí sola no demuestra una pérdida de servicio. [Registro de inspección de Unreal](../Saved/TrafficCompile/arquitectura-inventario-1206.log) · [Guía de continuidad y resultados de tráfico](../../CONTINUAR_BOGOTA_VOXEL.md)

