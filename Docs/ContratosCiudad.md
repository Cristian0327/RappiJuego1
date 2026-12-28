# Contratos de Bogotá Voxel

## Mapa y coordenadas

El lanzador de reparto usa /Game/Maps/Bogota_Repartos20. Comprueba el mapa explícito antes de interpretar registros. Las distancias de CitySimulation están en centímetros y los tiempos en segundos. En Network.csv, P muestrea la ruta cada metro, G enlaza el acceso y J define controlador y eje. Usa Road::GapTo para recorridos circulares. El campo light de Cola identifica la señal más cercana, incluso si se pasó hace metros.

## Tráfico y TransMilenio

- D es el centro sobre la ruta. Resta las dos semilongitudes para obtener la distancia libre al líder. No confundas la posición del centro con el parachoques.
- Conserva la comprobación de contacto físico en cada avance. Una prioridad de paso afecta a la reserva futura. No autoriza atravesar vehículos, al jugador ni peatones.
- Al resolver una espera mutua, evalúa las dos trayectorias de reversa y el espacio que necesita el otro al pasar. Si ninguna es viable, mantén las restricciones físicas. El turno debe caducar si el otro no avanza.
- Ruta 6 corresponde a los buses. Comprueba posición del andén y puertas cerradas en marcha. Para la prueba jugable de estación 3 a 2, espera junto a la puerta y camina hacia el bus al abrirse. Comprueba la bajada en el siguiente andén. Usa un perfil aislado.

## Peatones

Junction.h determina el comienzo del cruce. La fase de salida debe permitir terminar al peatón más lento. Comprueba pasos completados además de conflictSamples y walkingVehicleSamples. Revisa las salidas de Sidewalks.inl si cambia el mobiliario.

## Regresión de tráfico

Desde la raíz del espacio, usa un nombre de prueba nuevo. Compila BogotaVoxel Win64 Development antes de usar -Candidato. El lanzador normal conserva su ejecutable durante la prueba. El paquete local debe tener los recursos correspondientes al código probado.

```powershell
python -B -m unittest discover -s RappiJuego1/Tests/Trafico
./work/ComprobarCruces24.bat
./RappiJuego1/Tests/Trafico/Simular.ps1 referencia
./RappiJuego1/Tests/Trafico/Simular.ps1 candidata -Candidato
python -X utf8 RappiJuego1/Tests/Trafico/comparar.py work/referencia.log work/candidata.log --validar
```

Compara 600 s a 5 FPS de simulación fija con igual población. El modo --validar comprueba las metas de la intervención inicial de tráfico. Las líneas Cola se muestrean cada 5 s para esperas mayores de 15 s. Un cero de muestras no demuestra ausencia de esperas breves. La ejecución NullRHI no comprueba cámara, audio, fluidez gráfica ni entregas. Repite con imagen antes de un lanzamiento público.

## Ciudad 27

- El andén mantiene la cámara del personaje. Solo se bloquea la inclinación. Al abordar, abandonar el andén o perder el personaje, restaurar los límites anteriores y retirar las ocultaciones de proximidad. La cámara de viaje en bus sigue siendo independiente.
- El controlador 16 agrupa 70 y 71. El 26 conserva fases distintas para los giros. Al cruzar dos cebras consecutivas de la misma intersección, reservar hasta que pase la cola del vehículo y auditar cada cebra. Revisar las rutas 11 y 12 al cambiar el comienzo de la ruta circular.
- Adelantar.inl autoriza una maniobra de 30 m en tramos comprobados de las rutas 7, 11 y 13. Si cambia Network.csv, comprobar de nuevo rectas, distancia lateral, cruces y tráfico de frente. La frecuencia visual lejana pasa a 10 Hz desde 350 m y 5 Hz desde 650 m. Conservar las decisiones de tráfico y los pasos de peatones en cada paso de simulación.

Las siguientes pruebas usan perfiles nuevos y la compilación de desarrollo. Cambiar el identificador en cada repetición. Con -Instalado se prueba el EXE del lanzador.

```powershell
./RappiJuego1/Tests/Trafico/Recorrido.ps1 -Prueba Anden -Id viaje1 -Imagen
./RappiJuego1/Tests/Trafico/Recorrido.ps1 -Prueba Entrega -Id pedido1
./RappiJuego1/Tests/Trafico/Recorrido.ps1 -Prueba Paso -Id libre1
./RappiJuego1/Tests/Trafico/Recorrido.ps1 -Prueba Paso -Id ocupado1 -ConTrafico
```

La prueba de andén sitúa al jugador junto a la puerta, lo hace caminar al abrirse y verifica la bajada automática en la siguiente estación. Después lo devuelve a la calle para comprobar el eje vertical. En la entrega se traslada al personaje entre los objetivos del pedido y se usan las acciones normales para recoger, pagar y entregar. El paso se prueba con un obstáculo detenido en la ruta 13. Estos escenarios controlados se complementan con pruebas de conducción manual.

## Ciudad 28

- El personaje se sube a pie al avanzar hacia la puerta abierta desde la plataforma. Esperar quieto o caminar paralelo al vidrio no debe embarcar. La prueba Anden conserva su identificador de desarrollo y aplica movimiento al personaje. Comprueba que cruce el umbral y llegue al andén 2 con la cámara normal.
- El tráfico adicional se ajusta a Hour del reloj de la ciudad. Con -RecorridoLocal en desarrollo se puede fijar la hora de demanda sin tocar la iluminación ni la partida. Para medir con distinta población usa el auditor de Ciudad 28.
- Las tangentes de la circulación civil se interpolan por el arco corto. La velocidad máxima en cada tramo se calcula al cargar la red. yawMax es el mayor cambio de orientación de la colisión por paso de simulación entre carros y motos. La actualización visual lejana puede agrupar varios pasos.
- FootLinks.inl conecta extremos de cebras según el signo de Across. Cada enlace es reversible y va de bordillo a bordillo. Para regenerar o auditar la geometría tras cambiar los andenes, postes, adelantamientos o BoundsAt, actualizar las exportaciones en work y ejecutar python work/footlinks28.py --check. linked cuenta tramos de andén completados y arrivals cuenta destinos al final de un viaje a pie.
- Una reubicación Ciudad28 recycle actúa sobre un vehículo civil sin maniobras activas, detenido al menos 100 s, lejos del jugador y sin renderizado reciente, cuando otro lleva al menos 45 s detenido detrás. El salto no aporta metros al recorrido. Registrar cuántas reubicaciones hubo y evitar confundir esas salidas de cola con circulación natural.
- Los ensayos con motor se ejecutan en serie y con identificadores nuevos.

```powershell
./RappiJuego1/Tests/Trafico/Simular.ps1 dia28 -Hora 9
./RappiJuego1/Tests/Trafico/Simular.ps1 noche28 -Hora 22
python -B -X utf8 RappiJuego1/Tests/Trafico/validar_ciudad28.py work/dia28.log work/noche28.log
```

## Ciudad 29

- Repetir las simulaciones con identificadores nuevos y ejecutar `python -B -X utf8 RappiJuego1/Tests/Trafico/validar_esperas.py work/dia29.log work/noche29.log`. Una espera continua superior a 60 s en cualquier momento falla la prueba. Se incluye el tiempo de puertas abiertas. El máximo se acumula por paso.
- La selección de vecinos se actualiza cada medio segundo. Al superar 380 m se filtra a 90 m y se vuelve a la lista completa al regresar a 320 m. Mantener el contacto físico, los semáforos y el movimiento en cada paso.
- Los eventos Ciudad29 recycle requieren un civil remoto fuera de vista detenido al menos 40 s y otro vehículo bloqueado detrás durante más de 22 s. Informar siempre los recuentos por separado.
- Al editar Network.csv comprobar las salidas en ambas direcciones del control 19, los dos pasos por 113, la unión de 26–28 y el retorno por 102 alrededor del origen de la ruta 29. Para el ciclo adaptativo conservar el despeje completo de todo peatón que ya esté cruzando.

## Ciudad 30

- El bus distante usa la coordenada de ruta, la velocidad, el índice del líder y una ventana de eventos. Conserva la reserva lógica de la vía y el control de contacto en cada avance. El actor oculto queda sin colisión de Unreal hasta reposicionarlo. No usar la posición del actor oculto para calcular el tráfico.
- Entra a más de 460 m y vuelve al acercarse a 390 m, al viajar en él o al aproximarse a 95 m de una parada. Mantener también la comprobación de cercanía entre escaneos para traslados del personaje. El índice del líder supone que los buses no se adelantan entre sí.
- La ventana de eventos va de 150 m atrás a 120 m adelante y se renueva cada medio segundo. Revisar estos márgenes si cambia la velocidad máxima, el tamaño de la reserva o el intervalo de búsqueda. Conservar las puertas y los pasajeros en modo completo.
- Ejecutar `python -B -X utf8 RappiJuego1/Tests/Trafico/validar_hibrido.py work/Sim30b.log work/Noche30b.log` sobre los registros de referencia. Para nuevas simulaciones usar otros nombres. Los pasos simplificados cuentan actualizaciones por bus, sin equivalencia directa con FPS.

## Ciudad 31

- ConnectTrips empareja a quien terminó un recorrido a pie con quien bajó hace al menos 8 s y ya acabó su paseo por el andén. Conserva los actores y empareja personas con movilidad similar. El acceso intermedio se abstrae a más de 150 m del jugador, sin renderizado reciente y a un máximo de 140 m entre extremos. No es una ruta peatonal continua por la entrada física.
- connections contabiliza pares. streetBoarded solo aumenta al embarcar y continued al asignar un nuevo viaje a pie al pasajero que bajó. Para auditar los registros de referencia usar `python -B -X utf8 RappiJuego1/Tests/Trafico/validar_conexiones.py work/Sim31b.log work/Noche31b.log`. Incluye el auditor del modo híbrido y de esperas.
- Con menos de 36 extras se da hasta 54 s a las colas sin bloqueador identificado antes de considerar reubicarlas. Con 36 o más extras o ante un obstáculo identificado rige el umbral de 40 s. Mantener las restricciones de visibilidad y proximidad.
- Demand puede retirar un extra fuera de vista de la misma clase que el último de la lista. Al compactar se actualizan las referencias de maniobras y bloqueos, la huella, el caché de trayectorias y el escaneo de vecinos. Mantener fijos los índices de la flota base.
- Para medir el ejecutable instalado en la cámara inicial ejecutar `./work/Medir31.ps1 identificadorNuevo` sin otra instancia del juego. Usa las marcas de tiempo y fotogramas entre los segundos 5 y 15 de una ventana renderizada oculta a 1280 × 720, sin sincronización vertical y con demanda de las 22 h.
