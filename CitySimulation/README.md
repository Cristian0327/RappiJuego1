# Bogotá City Simulation

Para jugar con el repartidor, abrir Jugar_Repartos_Voxel.bat en la raíz. El lanzador selecciona /Game/Maps/Bogota_Repartos20 con Bogota_Calles20 en outputs/Repartos20/Windows. Usar Jugar_Repartos_Anterior.bat para el paquete previo. El mapa original Bogota_Juego_Final sigue siendo el predeterminado del proyecto.

Para inspeccionar cruces con cámaras de prueba, abrir «Abrir Cruces en Unreal» y pulsar Play en /Game/Maps/Bogota_Cruces_Revision19. Los controles de inspección solo se activan allí.

## Inspección durante Play

- C alterna avenida, vista a altura del conductor, vista aérea, seguimiento del bus y cámara de puertas.
- Las flechas izquierda y derecha seleccionan otro cruce o bus según la vista.
- V invierte el sentido de observación o el costado de la cámara.
- La vista de conductor es una cámara fija de inspección. El recorrido del jugador pertenece al mapa de domicilios.

## Datos y geometría

Desde la raíz, work/inventario19.py y work/suelos19.py extraen en Unreal Editor las rutas y las superficies del nivel Bogota_Juego_Final. work/centros19.py emplea el nivel Bogota_Revision_Integral. Ejecutar work/trazar19.py, work/agrupar19.py y work/exportar19.py en ese orden con Python. Este último genera CitySimulation/Network.csv. Conservar las ediciones manuales antes de regenerar el nivel. work/crear_borrador19.py solo crea mapas nuevos. work/ajustar19.py ajusta las barras y los edificios en el nivel de revisión.

Las medidas son centímetros en espacio mundial. Las filas C definen los cruces y P contiene puntos de ruta a intervalos de un metro. G vincula un acceso y su distancia a un cruce. J asigna su controlador y eje de movimiento. T representa el actor de estación y S la parada calculada en cada sentido de la ruta 6.

## Alcance y comprobaciones

Los controladores agrupan pasos cercanos a una misma intersección por orientación. Las solicitudes peatonales esperan a que se liberen las franjas. Un vehículo que rebasa la línea de parada conserva la prioridad de salida. Los buses articulados usan el esqueleto de TransMilenio, con paradas de ocho segundos y un intercambio de pasajeros de prueba por parada. El pasajero se oculta durante el trayecto. Los pasajeros que bajan pueden volver a hacer fila.

Tests/Junction.cpp prueba la exclusión de fases a 15, 30 y 60 FPS. Los contadores conflictSamples y walkingVehicleSamples evalúan fases de un mismo controlador y ocupación longitudinal de las cebras sobre los accesos registrados. Los actores todavía no tienen colisión física y estos contadores no detectan todos los conflictos espaciales entre rutas. Falta validar los giros, las maniobras, las rutinas de población, las animaciones en andenes, los horarios y la convivencia con el jugador.

Las mallas SM_DobleNormal y SM_DobleCompacta de /Game/CitySimulation se asignan durante Play en el mapa de revisión. La abertura en la cara opuesta está girada 180 grados. Al cambiar la ruta 6, comprobar la alineación de las dos puertas y el escalón con la cámara de andén. El registro Ciudad20 dock indica el error longitudinal en centímetros y la distancia lateral al centro de la estación.
