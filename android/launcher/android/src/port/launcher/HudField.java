package port.launcher;

import android.content.Context;
import java.util.Properties;

/** Append fields at the end: their bits are saved in the player's HUD settings. */
enum HudField {
    GRAPH("FPS graph", "График FPS", "FPS-Diagramm", "Wykres FPS",
            "Graphique des FPS", "Grafico FPS", "Gráfico de FPS", "Graf FPS"),
    RANGE("Min / max frame time (ms)", "Мин. / макс. время кадра (мс)", "Min. / max. Bildzeit (ms)", "Min. / maks. czas klatki (ms)",
            "Temps d’image min. / max. (ms)", "Tempo frame min. / max. (ms)", "Tiempo de fotograma mín. / máx. (ms)", "Min. / max. čas snímku (ms)"),
    CPU("Processor", "Процессор", "Prozessor", "Procesor",
            "Processeur", "Processore", "Procesador", "Procesor"),
    CLOCK("CPU frequencies", "Частоты процессора", "CPU-Takt", "Taktowanie CPU",
            "Fréquences du CPU", "Frequenze CPU", "Frecuencias de CPU", "Frekvence CPU"),
    LOAD("CPU load and busiest threads", "Загрузка CPU и активные потоки", "CPU-Last und aktive Threads", "Obciążenie CPU i aktywne wątki",
            "Charge du CPU et fils les plus actifs", "Carico CPU e thread più attivi", "Carga de CPU e hilos más activos", "Vytížení CPU a nejaktivnější vlákna"),
    CPU_TEMP("CPU temperature", "Температура CPU", "CPU-Temperatur", "Temperatura CPU",
            "Température du CPU", "Temperatura CPU", "Temperatura de CPU", "Teplota CPU"),
    GPU("Graphics processor", "Графический процессор", "Grafikprozessor", "Procesor graficzny",
            "Processeur graphique", "Processore grafico", "Procesador gráfico", "Grafický procesor"),
    DRIVER("Graphics driver", "Драйвер графики", "Grafiktreiber", "Sterownik graficzny",
            "Pilote graphique", "Driver grafico", "Controlador gráfico", "Grafický ovladač"),
    API("Renderer and API version", "Рендерер и версия API", "Renderer und API-Version", "Renderer i wersja API",
            "Moteur de rendu et version de l’API", "Renderer e versione API", "Motor gráfico y versión de API", "Vykreslování a verze API"),
    GPU_TEMP("GPU temperature", "Температура GPU", "GPU-Temperatur", "Temperatura GPU",
            "Température du GPU", "Temperatura GPU", "Temperatura de GPU", "Teplota GPU"),
    RAM("Memory usage", "Использование памяти", "Speicherbelegung", "Użycie pamięci",
            "Mémoire utilisée", "Utilizzo memoria", "Uso de memoria", "Využití paměti"),
    THERMAL("Thermal status and game mode", "Нагрев и игровой режим", "Thermostatus und Spielmodus", "Stan termiczny i tryb gry",
            "État thermique et mode jeu", "Stato termico e modalità gioco", "Estado térmico y modo de juego", "Teplotní stav a herní režim"),
    BATTERY("Battery level and temperature", "Заряд и температура батареи", "Akkustand und Temperatur", "Poziom i temperatura baterii",
            "Niveau et température de la batterie", "Carica e temperatura batteria", "Nivel y temperatura de batería", "Stav nabití a teplota baterie"),
    POWER("Battery power (W)", "Мощность батареи (Вт)", "Akkuleistung (W)", "Moc baterii (W)",
            "Puissance de la batterie (W)", "Potenza batteria (W)", "Potencia de batería (W)", "Výkon baterie (W)"),
    SCREEN("Display, refresh rate and FPS limit", "Экран, частота и лимит FPS", "Display, Frequenz und FPS-Limit", "Ekran, odświeżanie i limit FPS",
            "Écran, rafraîchissement et limite FPS", "Schermo, frequenza e limite FPS", "Pantalla, frecuencia y límite de FPS", "Displej, obnovovací frekvence a limit FPS");

    static final String KEY = "hud.rows";
    static final int FRAMES = GRAPH.bit | RANGE.bit;
    static final int ALL = (1 << values().length) - 1;
    final int bit = 1 << ordinal();
    final String[] title;

    HudField(String... title) { this.title = title; }

    boolean in(int mask) { return (mask & bit) != 0; }

    static int mask(Properties prefs, String mode) {
        int legacy = "2".equals(mode) ? ALL : "1".equals(prefs.getProperty("option.fps_counter")) ? FRAMES : 0;
        return (int)State.getLong(prefs, KEY, legacy) & ALL;
    }

    static int read(Context context, String mode) { return mask(State.read(context, State.CHOICES), mode); }
}
