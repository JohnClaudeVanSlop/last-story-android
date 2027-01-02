package org.laststory.port;

import java.util.HashMap;
import java.util.Map;

/**
 * The menu's words and the short signs in the game's five languages (setting "language"; the same one the game takes). English is the key; %1, %2 ...
 * are put in. A text that is not here stays English. The names of buttons' actions, Load, Save, Back and so on are those of the game's own pages in
 * each language; its French says "vous", the others "du", "tú", "tu". Checked by uipreview\words.ps1: every page, every text there, and how it fits.
 */
final class Words {
    static final String[] CODES = {"en", "fr", "de", "es", "it"};
    private static volatile int now;
    /** For the check only: what was asked for and is not here, and what was made. */
    static java.util.Set<String> unknown, made;

    static void use(String code) { for (int i = 0; i < CODES.length; ++i) if (CODES[i].equals(code)) now = i; }
    static java.util.Locale locale() { return now == 0 ? java.util.Locale.UK : new java.util.Locale(CODES[now]); }

    static String of(String english, Object... parts) {
        if (english == null || english.isEmpty()) return "";
        String s = english;
        final int l = now;
        if (l > 0) {
            String[] all = TABLE.get(english);
            if (all != null) s = all[l];
            else if (unknown != null && !made.contains(english)) unknown.add(english);
        }
        if (parts.length > 0) {
            StringBuilder o = new StringBuilder();
            for (int i = 0; i < s.length(); ++i) {
                int n = s.charAt(i) == '%' && i + 1 < s.length() ? s.charAt(i + 1) - '1' : -1;
                if (n >= 0 && n < parts.length) { o.append(parts[n]); ++i; } else o.append(s.charAt(i));
            }
            s = o.toString();
        }
        if (made != null) made.add(s);
        return s;
    }
    /** A text made elsewhere in English (the game's program, a save's info.txt): also with something put in already. */
    static String told(String english) {
        if (now == 0 || TABLE.containsKey(english)) return of(english);
        for (String t : READY) {
            int at = t.indexOf("%1");
            String a = t.substring(0, at), b = t.substring(at + 2);
            if (english.length() >= a.length() + b.length() && english.startsWith(a) && english.endsWith(b)) return of(t, english.substring(a.length(), english.length() - b.length()));
        }
        return english;
    }
    private static final String[] READY = {
        "Critical moment %1", "ended by signal %1", "the game ended itself with %1", "the game is in a part that cannot be kept yet (%1)",
        "This file of the game is missing or damaged:\n\n%1\n\nCopy the game's files to the device again. Your saves are not touched.",
        "The game cannot write its data (%1).\n\nPress Try again. Your earlier saves are safe."};
    /** "12 MB"; in French "12 Mo". */
    static String size(String mb) { return now == 1 ? mb.replace("MB", "Mo") : mb; }
    /** "area 1-2, part 3", as it is kept with a save. */
    static String place(String kept) {
        java.util.regex.Matcher m = java.util.regex.Pattern.compile("area (\\S+), part (\\S+)").matcher(kept);
        return m.matches() ? of("area %1, part %2", m.group(1), m.group(2)) : of(kept);
    }
    /** "29 Dec 2026, 21:14:03", as it is kept with a save. */
    static String time(String kept) {
        if (now == 0) return kept;
        String s = kept;
        try {
            s = java.time.LocalDateTime.parse(kept, java.time.format.DateTimeFormatter.ofPattern("d MMM yyyy, HH:mm:ss", java.util.Locale.UK))
                .format(java.time.format.DateTimeFormatter.ofPattern("d MMM yyyy, HH:mm:ss", locale()));
        } catch (java.time.DateTimeException e) { /* a folder's name, or another way to write it: as it is */ }
        if (made != null) made.add(s);
        return s;
    }

    private static final String[][] ALL = {
        // en, fr, de, es, it
        // ---- everywhere
        {"Back", "Retour", "Zurück", "Atrás", "Indietro"},
        {"Change", "Modifier", "Ändern", "Cambiar", "Cambia"},
        {"Select", "Choisir", "Wählen", "Elegir", "Scegli"},
        {"Cancel", "Annuler", "Abbrechen", "Cancelar", "Annulla"},
        {"Load", "Charger", "Laden", "Cargar", "Carica"},
        {"Delete", "Effacer", "Löschen", "Borrar", "Cancella"},
        {"Yes", "Oui", "Ja", "Sí", "Sì"},
        {"No", "Non", "Nein", "No", "No"},
        {"On", "Oui", "Ein", "Sí", "Sì"},
        {"Off", "Non", "Aus", "No", "No"},
        {"Auto", "Auto", "Auto", "Auto", "Auto"},
        {"Low", "Faible", "Niedrig", "Baja", "Bassa"},
        {"Medium", "Moyenne", "Mittel", "Media", "Media"},
        {"High", "Élevée", "Hoch", "Alta", "Alta"},
        {"Standard", "Standard", "Standard", "Estándar", "Standard"},
        {"Asks once more.", "Une confirmation sera demandée.", "Fragt noch einmal nach.", "Se pedirá confirmación.", "Verrà chiesta conferma."},
        {"None yet.", "Aucune pour l'instant.", "Noch keine.", "Aún no hay.", "Ancora nessuno."},
        {"Reset to Default", "Réinitialiser", "Auf Standard zurück", "Valores por defecto", "Ripristina"},

        // ---- the first page
        {"Paused", "Pause", "Pause", "Pausa", "Pausa"},
        {"While you play\n%1: quick save\n%2: quick load\n%3: critical moment\n\nVersion %4",
         "Pendant la partie\n%1 : sauvegarde rapide\n%2 : chargement rapide\n%3 : moment critique\n\nVersion %4",
         "Während du spielst\n%1: schnell speichern\n%2: schnell laden\n%3: kritischer Moment\n\nVersion %4",
         "Mientras juegas\n%1: guardado rápido\n%2: carga rápida\n%3: momento crítico\n\nVersión %4",
         "Mentre giochi\n%1: salvataggio rapido\n%2: caricamento rapido\n%3: momento critico\n\nVersione %4"},
        {"Resume", "Reprendre", "Weiterspielen", "Continuar", "Riprendi"},
        {"Back to the game. Also: B, or Back.", "Retour au jeu. Aussi avec B ou Retour.", "Zurück zum Spiel. Auch mit B oder Zurück.", "Vuelve al juego. También con B o Atrás.", "Torna al gioco. Anche con B o Indietro."},
        {"Quick Saves", "Sauvegardes rapides", "Schnellspeicher", "Guardados rápidos", "Salvataggi rapidi"},
        {"Save this moment, or go back to one of the last five. Quick save: %1. Quick load: %2.",
         "Sauvegardez ce moment ou revenez à l'un des cinq derniers. Sauvegarde rapide : %1. Chargement rapide : %2.",
         "Speichere diesen Moment oder kehre zu einem der letzten fünf zurück. Schnell speichern: %1. Schnell laden: %2.",
         "Guarda este momento o vuelve a uno de los cinco últimos. Guardado rápido: %1. Carga rápida: %2.",
         "Salva questo momento o torna a uno degli ultimi cinque. Salvataggio rapido: %1. Caricamento rapido: %2."},
        {"Controls", "Commandes", "Steuerung", "Controles", "Comandi"},
        {"Button layout and mapping, touch controls, gyro aiming.", "Disposition et attribution des boutons, commandes tactiles, visée gyroscopique.", "Tastenanordnung und -belegung, Touch-Steuerung, Zielen durch Bewegen.",
         "Disposición y asignación de botones, controles táctiles, puntería con giroscopio.", "Disposizione e assegnazione dei tasti, comandi touch, mira con giroscopio."},
        {"Graphics", "Graphismes", "Grafik", "Gráficos", "Grafica"},
        {"Frame rate, resolution, visual effects, performance overlay.", "Images par seconde, résolution, effets visuels, affichage des performances.", "Bildrate, Auflösung, visuelle Effekte, Leistungsanzeige.",
         "Fotogramas por segundo, resolución, efectos visuales, datos de rendimiento.", "Frequenza dei fotogrammi, risoluzione, effetti visivi, dati sulle prestazioni."},
        {"Language", "Langue", "Sprache", "Idioma", "Lingua"},
        {"This menu changes at once, the game when you quit and start it again. Then load a save of the game's own: a quick save keeps the language it was made in.",
         "Ce menu change tout de suite ; le jeu, après l'avoir quitté et relancé. Chargez alors une sauvegarde du jeu lui-même : une sauvegarde rapide garde la langue dans laquelle elle a été faite.",
         "Dieses Menü ändert sich sofort, das Spiel nach dem Beenden und Neustarten. Lade dann einen Spielstand des Spiels selbst: Ein Schnellspeicherstand behält die Sprache, in der er entstand.",
         "Este menú cambia al momento; el juego, al salir y volver a iniciarlo. Carga entonces una partida guardada del propio juego: un guardado rápido conserva el idioma en que se hizo.",
         "Questo menu cambia subito, il gioco dopo averlo chiuso e riavviato. Carica poi un salvataggio del gioco stesso: un salvataggio rapido conserva la lingua in cui è stato fatto."},
        {"Test Options", "Options de test", "Testoptionen", "Opciones de prueba", "Opzioni di prova"},
        {"Critical moments, reports, slowdown recorder.", "Moments critiques, rapports, relevé des ralentissements.", "Kritische Momente, Berichte, Ruckler-Aufnahme.",
         "Momentos críticos, informes, registro de ralentizaciones.", "Momenti critici, rapporti, registro dei rallentamenti."},
        {"Quit Game", "Quitter le jeu", "Spiel beenden", "Salir del juego", "Esci dal gioco"},
        {"Closes the game. Unsaved progress is lost.", "Ferme le jeu. La progression non sauvegardée est perdue.", "Schließt das Spiel. Nicht gespeicherter Fortschritt geht verloren.", "Cierra el juego. Se pierde el progreso no guardado.", "Chiude il gioco. I progressi non salvati andranno persi."},
        {"Quit Game?", "Quitter le jeu ?", "Spiel beenden?", "¿Salir del juego?", "Uscire dal gioco?"},
        {"Unsaved progress is lost.", "La progression non sauvegardée est perdue.", "Nicht gespeicherter Fortschritt geht verloren.", "Se pierde el progreso no guardado.", "I progressi non salvati andranno persi."},
        {"Quit", "Quitter", "Beenden", "Salir", "Esci"},

        // ---- Controls
        {"Button Layout", "Disposition", "Tastenanordnung", "Disposición", "Disposizione"},
        {"Nintendo: A is A and B is B, as printed. Xbox: A and B change places, and X and Y. In this menu it counts from the next time.",
         "Nintendo : A est A et B est B, comme inscrit. Xbox : A et B sont échangés, X et Y aussi. Dans ce menu, cela compte dès la prochaine ouverture.",
         "Nintendo: A ist A und B ist B, wie aufgedruckt. Xbox: A und B tauschen die Plätze, X und Y auch. In diesem Menü gilt es ab dem nächsten Öffnen.",
         "Nintendo: A es A y B es B, como está impreso. Xbox: A y B se intercambian, y también X e Y. En este menú se aplica la próxima vez que lo abras.",
         "Nintendo: A è A e B è B, come stampato. Xbox: A e B si scambiano, e anche X e Y. In questo menu vale dalla prossima apertura."},
        {"Button Mapping", "Attribution des boutons", "Tastenbelegung", "Asignar botones", "Assegna tasti"},
        {"Choose what each button does, or reset them all.", "Choisissez ce que fait chaque bouton, ou réinitialisez-les tous.", "Lege fest, was jede Taste tut, oder setze alle zurück.", "Elige qué hace cada botón o restablécelos todos.", "Scegli cosa fa ogni tasto, o ripristinali tutti."},
        {"Touch Controls", "Commandes tactiles", "Touch-Steuerung", "Controles táctiles", "Comandi touch"},
        {"A controller on the touch screen: on or off, sticks, size, opacity, and where each button is.",
         "Une manette sur l'écran tactile : affichage, sticks, taille, opacité et place de chaque bouton.",
         "Ein Controller auf dem Touchscreen: ein oder aus, Sticks, Größe, Deckkraft und der Platz jeder Taste.",
         "Un mando en la pantalla táctil: mostrarlo o no, sticks, tamaño, opacidad y lugar de cada botón.",
         "Un controller sul touch screen: attivo o no, levette, dimensioni, opacità e posizione di ogni tasto."},
        {"Gyro Aiming", "Visée gyroscopique", "Zielen durch Bewegen", "Puntería con giroscopio", "Mira con giroscopio"},
        {"Move the device to move the crosshair: on or off, sensitivity, and direction.", "Bougez l'appareil pour déplacer le viseur : activation, sensibilité et sens.", "Bewege das Gerät, um das Fadenkreuz zu bewegen: ein oder aus, Empfindlichkeit und Richtung.",
         "Mueve el dispositivo para mover la mirilla: activarlo o no, sensibilidad y dirección.", "Muovi il dispositivo per muovere il mirino: attivo o no, sensibilità e direzione."},

        // ---- Graphics
        {"Frame Rate", "Images par seconde", "Bildrate", "Fotogramas", "Fotogrammi"},
        {"30 FPS", "30 FPS", "30 FPS", "30 FPS", "30 FPS"},
        {"60 FPS", "60 FPS", "60 FPS", "60 FPS", "60 FPS"},
        {"60 FPS Interpolated", "60 FPS interpolés", "60 FPS interpoliert", "60 FPS interpolados", "60 FPS interpolati"},
        {"60 FPS Adaptive", "60 FPS adaptatifs", "60 FPS adaptiv", "60 FPS adaptativos", "60 FPS adattivi"},
        {"60 FPS Native", "60 FPS natifs", "60 FPS nativ", "60 FPS nativos", "60 FPS nativi"},
        {"Interpolated: the game runs at 30, and frames are added in between. Native: the game itself runs at 60 and also responds sooner (still being tested). Adaptive: native, but interpolated where a place is too heavy. Cutscenes stay at 30.",
         "Interpolés : le jeu tourne à 30, des images sont ajoutées entre les siennes. Natifs : le jeu tourne lui-même à 60 et répond plus vite (en test). Adaptatifs : natifs, mais interpolés là où c'est trop lourd. Les cinématiques restent à 30.",
         "Interpoliert: Das Spiel läuft mit 30, dazwischen werden Bilder ergänzt. Nativ: Das Spiel selbst läuft mit 60 und reagiert schneller (noch im Test). Adaptiv: nativ, aber interpoliert, wo es zu viel wird. Zwischensequenzen bleiben bei 30.",
         "Interpolados: el juego va a 30 y se añaden fotogramas intermedios. Nativos: el propio juego va a 60 y responde antes (aún en pruebas). Adaptativos: nativos, pero interpolados donde es demasiado. Las escenas siguen a 30.",
         "Interpolati: il gioco va a 30 e si aggiungono fotogrammi intermedi. Nativi: il gioco stesso va a 60 e risponde prima (ancora in prova). Adattivi: nativi, ma interpolati dove è troppo pesante. I filmati restano a 30."},
        {"60: smoother; the game runs at 30, and frames are added in between. 30: a cooler device and longer battery life. The game's speed is the same. Cutscenes stay at 30.",
         "60 : plus fluide ; le jeu tourne à 30, des images sont ajoutées entre les siennes. 30 : l'appareil chauffe moins et la batterie dure plus longtemps. La vitesse du jeu est la même. Les cinématiques restent à 30.",
         "60: flüssiger; das Spiel läuft mit 30, dazwischen werden Bilder ergänzt. 30: Das Gerät bleibt kühler und der Akku hält länger. Das Spieltempo ist gleich. Zwischensequenzen bleiben bei 30.",
         "60: más fluido; el juego va a 30 y se añaden fotogramas intermedios. 30: el dispositivo se calienta menos y la batería dura más. La velocidad del juego es la misma. Las escenas siguen a 30.",
         "60: più fluido; il gioco va a 30 e si aggiungono fotogrammi intermedi. 30: il dispositivo scalda meno e la batteria dura di più. La velocità del gioco è la stessa. I filmati restano a 30."},
        {"Resolution", "Résolution", "Auflösung", "Resolución", "Risoluzione"},
        {"The resolution while you play. Higher is sharper, but more work for the graphics chip: lower it if the game gets slow. 1440p is for a fast device.",
         "La résolution pendant la partie. Plus haute, l'image est plus nette, mais la puce graphique travaille plus : baissez-la si le jeu ralentit. 1440p demande un appareil rapide.",
         "Die Auflösung beim Spielen. Höher ist schärfer, aber mehr Arbeit für den Grafikchip: Stelle sie niedriger, wenn das Spiel langsam wird. 1440p ist für schnelle Geräte.",
         "La resolución mientras juegas. Más alta es más nítida, pero exige más al chip gráfico: bájala si el juego va lento. 1440p es para dispositivos rápidos.",
         "La risoluzione mentre giochi. Più alta è più nitida, ma impegna di più il chip grafico: abbassala se il gioco rallenta. 1440p è per dispositivi veloci."},
        {"Dynamic Resolution", "Résolution dynamique", "Dynamische Auflösung", "Resolución dinámica", "Risoluzione dinamica"},
        {"Only with 1080p or 1440p, and 60 FPS. On: drops to 960p while a fight is too much for the graphics chip, then goes back. Off: always the full resolution, but some frames may be skipped.",
         "Seulement en 1080p ou 1440p et à 60 FPS. Oui : passe en 960p tant qu'un combat est trop lourd pour la puce graphique, puis revient. Non : toujours la pleine résolution, mais des images peuvent sauter.",
         "Nur mit 1080p oder 1440p und 60 FPS. Ein: sinkt auf 960p, solange ein Kampf zu viel für den Grafikchip ist, und steigt danach wieder. Aus: immer volle Auflösung, aber einzelne Bilder können ausfallen.",
         "Solo con 1080p o 1440p y 60 FPS. Sí: baja a 960p mientras un combate es demasiado para el chip gráfico y luego vuelve. No: siempre la resolución completa, pero puede saltarse algún fotograma.",
         "Solo con 1080p o 1440p e 60 FPS. Sì: scende a 960p finché uno scontro è troppo per il chip grafico, poi torna su. No: sempre la risoluzione piena, ma qualche fotogramma può saltare."},
        {"Cutscene Resolution", "Résolution des cinématiques", "Auflösung in Sequenzen", "Resolución en escenas", "Risoluzione dei filmati"},
        {"The resolution in cutscenes.", "La résolution pendant les cinématiques.", "Die Auflösung in Zwischensequenzen.", "La resolución en las escenas.", "La risoluzione nei filmati."},
        {"Same as Gameplay", "Comme en jeu", "Wie im Spiel", "Como al jugar", "Come in gioco"},
        {"480p", "480p", "480p", "480p", "480p"}, {"960p", "960p", "960p", "960p", "960p"}, {"1080p", "1080p", "1080p", "1080p", "1080p"}, {"1440p", "1440p", "1440p", "1440p", "1440p"},
        {"Frame Pacing", "Cadence des images", "Bildausgabe", "Ritmo de imagen", "Ritmo dei fotogrammi"},
        {"Low Latency", "Faible latence", "Geringe Verzögerung", "Baja latencia", "Bassa latenza"},
        {"Smooth", "Fluide", "Gleichmäßig", "Fluido", "Fluido"},
        {"Only with 60 FPS. Low latency: your presses show as early as possible, but a frame may be skipped now and then. Smooth: every frame is shown, one sixtieth of a second later.",
         "Seulement à 60 FPS. Faible latence : vos actions se voient au plus tôt, mais une image peut sauter de temps en temps. Fluide : chaque image est affichée, un soixantième de seconde plus tard.",
         "Nur mit 60 FPS. Geringe Verzögerung: Deine Eingaben sind so früh wie möglich zu sehen, aber ab und zu kann ein Bild ausfallen. Gleichmäßig: Jedes Bild wird gezeigt, eine Sechzigstelsekunde später.",
         "Solo con 60 FPS. Baja latencia: lo que pulsas se ve lo antes posible, pero a veces puede saltarse un fotograma. Fluido: se muestran todos, una sesentava de segundo más tarde.",
         "Solo con 60 FPS. Bassa latenza: ciò che premi si vede il prima possibile, ma ogni tanto un fotogramma può saltare. Fluido: si vedono tutti, un sessantesimo di secondo più tardi."},
        {"Visual Effects", "Effets visuels", "Visuelle Effekte", "Efectos visuales", "Effetti visivi"},
        {"Bloom, colour grading, depth of field, light shafts and shadows.", "Halos lumineux, étalonnage, profondeur de champ, rayons de lumière et ombres.", "Leuchten, Farbstimmung, Tiefenschärfe, Lichtstrahlen und Schatten.",
         "Resplandor, tono de color, profundidad de campo, rayos de luz y sombras.", "Bagliore, tonalità dei colori, profondità di campo, raggi di luce e ombre."},
        {"Performance Overlay", "Affichage des performances", "Leistungsanzeige", "Datos de rendimiento", "Dati prestazioni"},
        {"A small line at the top while you play: frames per second, the game's own frame rate, and battery.", "Une petite ligne en haut pendant la partie : images par seconde, cadence propre du jeu et batterie.", "Eine kleine Zeile oben beim Spielen: Bilder pro Sekunde, die eigene Bildrate des Spiels und der Akku.",
         "Una línea pequeña arriba mientras juegas: fotogramas por segundo, ritmo propio del juego y batería.", "Una piccola riga in alto mentre giochi: fotogrammi al secondo, ritmo proprio del gioco e batteria."},
        {"Bottom Screen", "Écran du bas", "Unterer Bildschirm", "Pantalla inferior", "Schermo inferiore"},
        {"On: your party and the map are on the lower screen, and the top one is free of them. Off: everything is on the top screen. If you switch the lower screen off yourself, choose Off here too.",
         "Oui : votre groupe et la carte sont sur l'écran du bas, et celui du haut en est libéré. Non : tout est en haut. Si vous éteignez vous-même l'écran du bas, choisissez aussi Non ici.",
         "Ein: Deine Gruppe und die Karte sind auf dem unteren Bildschirm, der obere ist frei davon. Aus: Alles ist oben. Wenn du den unteren Bildschirm selbst ausschaltest, wähle auch hier Aus.",
         "Sí: tu grupo y el mapa están en la pantalla inferior y la de arriba queda libre. No: todo está arriba. Si apagas tú la pantalla inferior, elige No también aquí.",
         "Sì: il gruppo e la mappa sono sullo schermo inferiore e quello in alto resta libero. No: tutto è in alto. Se spegni tu lo schermo inferiore, scegli No anche qui."},

        {"Widescreen", "Écran large", "Breitbild", "Pantalla ancha", "Schermo largo"},
        {"For screens wider than 16:9: more of the game is seen at the sides, in place of black bars. On other screens nothing changes. Still being tested. Counts from the next start.", "Pour les écrans plus larges que 16:9 : le jeu montre davantage sur les côtés, au lieu de bandes noires. Sur les autres, rien ne change. Encore en test. Dès le prochain démarrage.", "Für Bildschirme breiter als 16:9: Das Spiel zeigt an den Seiten mehr, statt schwarzer Balken. Auf anderen ändert sich nichts. Wird noch getestet. Gilt ab dem nächsten Start.", "Para pantallas más anchas que 16:9: el juego muestra más a los lados, en vez de bandas negras. En las demás no cambia nada. Aún en pruebas. Desde el próximo inicio.", "Per schermi più larghi di 16:9: il gioco mostra di più ai lati, al posto delle bande nere. Sugli altri non cambia nulla. Ancora in prova. Dal prossimo avvio."},
        // ---- the add-ons (Packs)
        {"Add-Ons", "Extensions", "Erweiterungen", "Complementos", "Contenuti extra"},
        {"Japanese voices and HD textures, out of files you downloaded.", "Voix japonaises et textures HD, à partir de fichiers que vous avez téléchargés.", "Japanische Stimmen und HD-Texturen, aus Dateien, die du heruntergeladen hast.", "Voces japonesas y texturas HD, a partir de archivos que has descargado.", "Voci giapponesi e texture HD, da file che hai scaricato."},
        {"Japanese voices: the undub patch for this game (v1.2). HD textures: a pack for Dolphin with DDS files.\n\nPut the downloaded .7z files into a folder of their own, as they are, and choose it. Nothing has to be unpacked.", "Voix japonaises : le patch undub de ce jeu (v1.2). Textures HD : un pack pour Dolphin en DDS.\n\nMettez les fichiers .7z tels quels dans un dossier à part et choisissez-le.", "Japanische Stimmen: der Undub-Patch (v1.2). HD-Texturen: ein Paket für Dolphin mit DDS-Dateien.\n\nLeg die .7z-Dateien, wie sie sind, in einen eigenen Ordner und wähle ihn. Nichts muss entpackt werden.", "Voces japonesas: el parche undub de este juego (v1.2). Texturas HD: un pack para Dolphin en DDS.\n\nPon los archivos .7z tal cual en una carpeta propia y elígela. No hay que descomprimir nada.", "Voci giapponesi: la patch undub di questo gioco (v1.2). Texture HD: un pacchetto per Dolphin in DDS.\n\nMetti i file .7z così come sono in una cartella a parte e sceglila. Non serve estrarre nulla."},
        {"Japanese Voices", "Voix japonaises", "Japanische Stimmen", "Voces japonesas", "Voci giapponesi"},
        {"HD Textures", "Textures HD", "HD-Texturen", "Texturas HD", "Texture HD"},
        {"Not Added", "Absentes", "Nicht da", "Sin añadir", "Assenti"},
        {"At the Next Start", "Au prochain démarrage", "Beim nächsten Start", "En el próximo inicio", "Al prossimo avvio"},
        {"The original voices. With English text, some characters also have their original names. Counts from the next start. A quick save keeps the voices it was made with.", "Les voix d'origine. Avec le texte anglais, certains personnages ont aussi leur nom d'origine. Dès le prochain démarrage. Une sauvegarde rapide garde ses voix.", "Die Originalstimmen. Mit englischem Text haben manche Figuren auch ihre ursprünglichen Namen. Gilt ab dem nächsten Start. Ein Schnellspeicherstand behält seine Stimmen.", "Las voces originales. Con el texto en inglés, algunos personajes tienen también su nombre original. Desde el próximo inicio. Un guardado rápido conserva sus voces.", "Le voci originali. Con il testo inglese, alcuni personaggi hanno anche il nome originale. Dal prossimo avvio. Un salvataggio rapido mantiene le sue voci."},
        {"Sharper pictures on people, places and menus. Needs a fast device: switch it off if the game gets slow. Counts from the next start.", "Des images plus nettes : personnages, lieux et menus. Demande un appareil rapide : désactivez-les si le jeu ralentit. Dès le prochain démarrage.", "Schärfere Bilder auf Figuren, Orten und Menüs. Braucht ein schnelles Gerät: Schalte sie aus, wenn das Spiel langsam wird. Gilt ab dem nächsten Start.", "Imágenes más nítidas en personajes, lugares y menús. Necesita un dispositivo rápido: desactívalas si el juego va lento. Desde el próximo inicio.", "Immagini più nitide per personaggi, luoghi e menu. Serve un dispositivo veloce: disattivale se il gioco rallenta. Dal prossimo avvio."},
        {"Choose the Folder", "Choisir le dossier", "Ordner wählen", "Elegir la carpeta", "Scegli la cartella"},
        {"Android does not give an app the Download folder itself: make a folder inside it. Free space needed: 3 GB for the voices, about 11 GB for the textures.", "Android ne donne pas le dossier Download lui-même : créez un dossier à l'intérieur. Espace libre : 3 Go pour les voix, environ 11 Go pour les textures.", "Den Ordner Download selbst gibt Android nicht frei: Leg darin einen Ordner an. Freier Platz: 3 GB für die Stimmen, etwa 11 GB für die Texturen.", "Android no cede la propia carpeta Download: crea una carpeta dentro. Espacio libre: 3 GB para las voces, unos 11 GB para las texturas.", "Android non concede la cartella Download stessa: crea una cartella al suo interno. Spazio libero: 3 GB per le voci, circa 11 GB per le texture."},
        {"Delete Japanese Voices", "Supprimer les voix japonaises", "Japanische Stimmen löschen", "Borrar las voces japonesas", "Elimina le voci giapponesi"},
        {"Delete HD Textures", "Supprimer les textures HD", "HD-Texturen löschen", "Borrar las texturas HD", "Elimina le texture HD"},
        {"Delete Japanese Voices?", "Supprimer les voix japonaises ?", "Japanische Stimmen löschen?", "¿Borrar las voces japonesas?", "Eliminare le voci giapponesi?"},
        {"Delete HD Textures?", "Supprimer les textures HD ?", "HD-Texturen löschen?", "¿Borrar las texturas HD?", "Eliminare le texture HD?"},
        {"Makes room when you start the game again. Asks once more.", "Libère de la place au prochain démarrage du jeu. Demande confirmation.", "Macht Platz, wenn du das Spiel neu startest. Fragt noch einmal nach.", "Libera espacio cuando vuelvas a iniciar el juego. Pregunta una vez más.", "Libera spazio quando riavvii il gioco. Chiede ancora una volta."},
        {"Quick saves and critical moments made with them cannot be used any more. The game's own saves stay as they are.", "Les sauvegardes rapides et les moments critiques faits avec elles ne pourront plus servir. Les sauvegardes du jeu restent telles quelles.", "Schnellspeicherstände und kritische Momente, die mit ihnen gemacht wurden, gehen dann nicht mehr. Die eigenen Spielstände des Spiels bleiben, wie sie sind.", "Los guardados rápidos y los momentos críticos hechos con ellas ya no se podrán usar. Las partidas guardadas del propio juego se quedan como están.", "I salvataggi rapidi e i momenti critici fatti con esse non si potranno più usare. I salvataggi del gioco restano come sono."},
        {"The game's own textures are used again. Your saves stay as they are.", "Le jeu reprend ses propres textures. Vos sauvegardes restent telles quelles.", "Das Spiel nimmt wieder seine eigenen Texturen. Deine Spielstände bleiben, wie sie sind.", "El juego vuelve a usar sus propias texturas. Tus partidas guardadas se quedan como están.", "Il gioco usa di nuovo le proprie texture. I tuoi salvataggi restano come sono."},
        {"They are deleted when you start the game again.", "Elles seront supprimées au prochain démarrage du jeu.", "Sie werden gelöscht, wenn du das Spiel neu startest.", "Se borran cuando vuelvas a iniciar el juego.", "Vengono eliminate quando riavvii il gioco."},
        {"Looking through the folder…", "Recherche dans le dossier…", "Der Ordner wird durchsucht…", "Buscando en la carpeta…", "Ricerca nella cartella…"},
        {"This device has no page to choose a folder with.", "Cet appareil n'a pas de page pour choisir un dossier.", "Dieses Gerät hat keine Seite, um einen Ordner zu wählen.", "Este dispositivo no tiene página para elegir una carpeta.", "Questo dispositivo non ha una pagina per scegliere una cartella."},
        {"The folder could not be read.", "Le dossier n'a pas pu être lu.", "Der Ordner konnte nicht gelesen werden.", "No se pudo leer la carpeta.", "Non è stato possibile leggere la cartella."},
        {"Neither the undub patch nor a pack of HD textures was found in this folder.", "Ni le patch undub ni un pack de textures HD n'ont été trouvés dans ce dossier.", "In diesem Ordner ist weder der Undub-Patch noch ein Paket mit HD-Texturen.", "En esta carpeta no está ni el parche undub ni un pack de texturas HD.", "In questa cartella non c'è né la patch undub né un pacchetto di texture HD."},
        {"Found: %1. They are here already, and on from the next start.", "Trouvé : %1. Déjà présentes, et actives dès le prochain démarrage.", "Gefunden: %1. Schon da, und ab dem nächsten Start an.", "Encontrado: %1. Ya están aquí, y activas desde el próximo inicio.", "Trovato: %1. Sono già qui, e attive dal prossimo avvio."},
        {"Found: %1.\n\nThey are put in at the next start of the game. That can take ten minutes or more; keep the folder until then.", "Trouvé : %1.\n\nInstallation au prochain démarrage du jeu. Cela peut prendre dix minutes ou plus ; gardez le dossier jusque-là.", "Gefunden: %1.\n\nSie werden beim nächsten Start des Spiels eingesetzt. Das kann zehn Minuten oder länger dauern; behalte den Ordner bis dahin.", "Encontrado: %1.\n\nSe ponen en el próximo inicio del juego. Puede tardar diez minutos o más; conserva la carpeta hasta entonces.", "Trovato: %1.\n\nVengono inseriti al prossimo avvio del gioco. Può richiedere dieci minuti o più; conserva la cartella fino ad allora."},
        {"The Japanese voices are not there. The English ones are used.", "Les voix japonaises ne sont pas là. Le jeu utilise les anglaises.", "Die japanischen Stimmen sind nicht da. Es werden die englischen genommen.", "Las voces japonesas no están. Se usan las inglesas.", "Le voci giapponesi non ci sono. Si usano quelle inglesi."},
        {"The HD textures are not there. The game's own are used.", "Les textures HD ne sont pas là. Le jeu utilise les siennes.", "Die HD-Texturen sind nicht da. Das Spiel nimmt seine eigenen.", "Las texturas HD no están. El juego usa las suyas.", "Le texture HD non ci sono. Il gioco usa le proprie."},
        // ---- a graphics driver of the player's own
        {"Graphics Driver", "Pilote graphique", "Grafiktreiber", "Controlador gráfico", "Driver grafico"},
        {"Own File", "Fichier choisi", "Eigene Datei", "Archivo propio", "File scelto"},
        {"In Use", "Utilisé", "In Gebrauch", "En uso", "In uso"},
        {"The driver the graphics chip works with. Leave it as it is if the game runs well.", "Le pilote avec lequel fonctionne la puce graphique. N'y touchez pas si le jeu tourne bien.", "Der Treiber, mit dem der Grafikchip arbeitet. Lass ihn, wie er ist, wenn das Spiel gut läuft.", "El controlador con el que trabaja el chip gráfico. Déjalo como está si el juego va bien.", "Il driver con cui lavora il chip grafico. Lascialo com'è se il gioco va bene."},
        {"For Snapdragon devices where the game is slow or looks wrong. No driver comes with this app.\n\nA change counts when you start the game again. If it does not run, the device's own driver comes back.", "Pour les appareils Snapdragon où le jeu est lent ou s'affiche mal. L'application n'en contient pas.\n\nLe changement compte au prochain lancement. Si le jeu ne tourne pas, l'autre pilote revient.", "Für Snapdragon-Geräte, auf denen das Spiel langsam ist oder falsch aussieht. Die App bringt keinen mit.\n\nGilt ab dem nächsten Start. Läuft das Spiel nicht, kommt der Treiber des Geräts zurück.", "Para dispositivos Snapdragon en los que el juego va lento o se ve mal. La aplicación no trae ninguno.\n\nVale al reiniciar el juego. Si no funciona, vuelve el del dispositivo.", "Per dispositivi Snapdragon dove il gioco è lento o si vede male. L'app non ne contiene.\n\nVale al prossimo avvio. Se il gioco non va, torna quello del dispositivo."},
        {"The driver this device came with.", "Le pilote d'origine de cet appareil.", "Der Treiber, mit dem dieses Gerät kam.", "El controlador que trae este dispositivo.", "Il driver originale di questo dispositivo."},
        {"The driver you chose.", "Le pilote que vous avez choisi.", "Der Treiber, den du gewählt hast.", "El controlador que elegiste.", "Il driver che hai scelto."},
        {"Choose a File", "Choisir un fichier", "Datei wählen", "Elegir un archivo", "Scegli un file"},
        {"A driver is a .zip file, as emulators use them (Turnip, for instance). It takes the place of the one chosen before.", "Un pilote est un fichier .zip, comme pour les émulateurs (Turnip, par exemple). Il remplace celui choisi auparavant.", "Ein Treiber ist eine .zip-Datei, wie für Emulatoren (zum Beispiel Turnip). Er ersetzt den zuvor gewählten.", "Un controlador es un archivo .zip, como los de los emuladores (Turnip, por ejemplo). Sustituye al elegido antes.", "Un driver è un file .zip, come per gli emulatori (Turnip, per esempio). Prende il posto di quello scelto prima."},
        {"The driver is here. Quit the game and start it again to use it.", "Le pilote est là. Quittez le jeu et relancez-le pour l'utiliser.", "Der Treiber ist da. Beende das Spiel und starte es neu, um ihn zu benutzen.", "El controlador está listo. Sal del juego y vuelve a iniciarlo para usarlo.", "Il driver è pronto. Esci dal gioco e riavvialo per usarlo."},
        {"This file is not a graphics driver.", "Ce fichier n'est pas un pilote graphique.", "Diese Datei ist kein Grafiktreiber.", "Este archivo no es un controlador gráfico.", "Questo file non è un driver grafico."},
        {"This driver needs a newer version of Android.", "Ce pilote demande une version plus récente d'Android.", "Dieser Treiber braucht eine neuere Version von Android.", "Este controlador necesita una versión más reciente de Android.", "Questo driver richiede una versione più recente di Android."},
        {"The file could not be read.", "Le fichier n'a pas pu être lu.", "Die Datei konnte nicht gelesen werden.", "No se pudo leer el archivo.", "Impossibile leggere il file."},
        {"This device has no page to choose a file with.", "Cet appareil n'a pas de page pour choisir un fichier.", "Dieses Gerät hat keine Seite, um eine Datei zu wählen.", "Este dispositivo no tiene una página para elegir archivos.", "Questo dispositivo non ha una pagina per scegliere un file."},
        {"The game did not run with the chosen graphics driver. It uses the device's own again.", "Le jeu n'a pas tourné avec le pilote graphique choisi. Il utilise de nouveau celui de l'appareil.", "Das Spiel lief mit dem gewählten Grafiktreiber nicht. Es nimmt wieder den des Geräts.", "El juego no funcionó con el controlador gráfico elegido. Usa de nuevo el del dispositivo.", "Il gioco non ha funzionato con il driver grafico scelto. Usa di nuovo quello del dispositivo."},
        {"The chosen graphics driver does not work here. The game uses the device's own.\n(%1)", "Le pilote graphique choisi ne fonctionne pas ici. Le jeu utilise celui de l'appareil.\n(%1)", "Der gewählte Grafiktreiber geht hier nicht. Das Spiel nimmt den des Geräts.\n(%1)", "El controlador gráfico elegido no funciona aquí. El juego usa el del dispositivo.\n(%1)", "Il driver grafico scelto non funziona qui. Il gioco usa quello del dispositivo.\n(%1)"},
        // ---- Visual Effects
        {"By default everything is as in the original game. Changes show when you go back to the game.", "Par défaut, tout est comme dans le jeu d'origine. Les changements se voient au retour dans le jeu.", "Als Standard ist alles wie im Original. Änderungen siehst du, wenn du zum Spiel zurückkehrst.",
         "Por defecto todo es como en el juego original. Los cambios se ven al volver al juego.", "Di base tutto è come nel gioco originale. Le modifiche si vedono quando torni al gioco."},
        {"Bloom", "Halos lumineux", "Leuchten", "Resplandor", "Bagliore"},
        {"Bright places glow a little over their edges.", "Les zones claires débordent un peu en halo.", "Helle Stellen leuchten etwas über ihren Rand hinaus.", "Las zonas claras brillan un poco más allá de su borde.", "Le zone chiare brillano un po' oltre i bordi."},
        {"Colour Grading", "Étalonnage", "Farbstimmung", "Tono de color", "Tonalità"},
        {"The game tints each place: a cold forest, a warm town. Off: plain colours.", "Le jeu teinte chaque lieu : une forêt froide, une ville chaude. Non : couleurs brutes.", "Das Spiel tönt jeden Ort: ein kalter Wald, eine warme Stadt. Aus: schlichte Farben.",
         "El juego tiñe cada lugar: un bosque frío, una ciudad cálida. No: colores sin teñir.", "Il gioco dà una tinta a ogni luogo: un bosco freddo, una città calda. No: colori semplici."},
        {"Depth of Field", "Profondeur de champ", "Tiefenschärfe", "Profundidad de campo", "Profondità di campo"},
        {"In some places what is far away, or very near, is blurred.", "À certains endroits, ce qui est loin ou très près est flou.", "An manchen Orten ist Fernes oder sehr Nahes unscharf.", "En algunos lugares, lo lejano o muy cercano se ve borroso.", "In alcuni luoghi ciò che è lontano, o molto vicino, è sfocato."},
        {"Light Shafts", "Rayons de lumière", "Lichtstrahlen", "Rayos de luz", "Raggi di luce"},
        {"Rays of light in some places.", "Des rayons de lumière à certains endroits.", "Lichtstrahlen an manchen Orten.", "Rayos de luz en algunos lugares.", "Raggi di luce in alcuni luoghi."},
        {"Shadow Quality", "Qualité des ombres", "Schattenqualität", "Calidad de sombras", "Qualità delle ombre"},
        {"Standard: as in the original game. High: a character's shadow shows the whole figure. A little more work.", "Standard : comme dans le jeu d'origine. Élevée : l'ombre d'un personnage montre toute sa silhouette. Un peu plus de travail.", "Standard: wie im Original. Hoch: Der Schatten zeigt die ganze Figur. Etwas mehr Arbeit.",
         "Estándar: como en el juego original. Alta: la sombra de un personaje muestra toda su figura. Algo más de trabajo.", "Standard: come nel gioco originale. Alta: l'ombra di un personaggio mostra tutta la figura. Un po' più di lavoro."},
        {"As in the original game.", "Comme dans le jeu d'origine.", "Wie im Original.", "Como en el juego original.", "Come nel gioco originale."},

        // ---- Test Options
        {"You need none of this to play. It helps Claude to find and fix faults.", "Rien de ceci n'est nécessaire pour jouer. Cela aide Claude à trouver et à corriger les défauts.", "Zum Spielen brauchst du nichts davon. Es hilft Claude, Fehler zu finden und zu beheben.",
         "No necesitas nada de esto para jugar. Ayuda a Claude a encontrar y corregir fallos.", "Niente di tutto questo serve per giocare. Aiuta Claude a trovare e correggere i difetti."},
        {"Critical Moments", "Moments critiques", "Kritische Momente", "Momentos críticos", "Momenti critici"},
        {"Moments you marked with %1. They stay until you delete them here.", "Les moments marqués avec %1. Ils restent jusqu'à ce que vous les effaciez ici.", "Momente, die du mit %1 markiert hast. Sie bleiben, bis du sie hier löschst.",
         "Momentos que marcaste con %1. Se quedan hasta que los borres aquí.", "I momenti che hai segnato con %1. Restano finché non li cancelli qui."},
        {"Save Report", "Créer un rapport", "Bericht speichern", "Guardar informe", "Salva rapporto"},
        {"For a glitch you just saw: keeps the last ten seconds of pictures, the log, the settings and the place. While playing: %1.",
         "Pour un défaut que vous venez de voir : garde les dix dernières secondes d'images, le journal, les réglages et le lieu. Pendant la partie : %1.",
         "Für einen Fehler, den du gerade gesehen hast: behält die Bilder der letzten zehn Sekunden, das Protokoll, die Einstellungen und den Ort. Beim Spielen: %1.",
         "Para un fallo que acabas de ver: conserva las imágenes de los últimos diez segundos, el registro, los ajustes y el lugar. Mientras juegas: %1.",
         "Per un difetto appena visto: conserva le immagini degli ultimi dieci secondi, il registro, le impostazioni e il luogo. Mentre giochi: %1."},
        {"Slowdown Recorder", "Relevé des ralentissements", "Ruckler-Aufnahme", "Registro de ralentizaciones", "Registro rallentamenti"},
        {"Records slow places by itself while you play: on or off, what it found, and the space used.", "Relève tout seul les endroits lents pendant la partie : activation, ce qu'il a trouvé et la place utilisée.", "Zeichnet langsame Stellen beim Spielen von selbst auf: ein oder aus, was gefunden wurde und der belegte Platz.",
         "Registra por sí solo los lugares lentos mientras juegas: activarlo o no, lo que encontró y el espacio usado.", "Registra da solo i punti lenti mentre giochi: attivo o no, cosa ha trovato e lo spazio usato."},
        {"Short places to play for Claude, who plays the same presses again later to test new versions. Your own game waits meanwhile.",
         "De courts passages à jouer pour Claude, qui rejoue ensuite les mêmes touches pour tester de nouvelles versions. Votre partie attend pendant ce temps.",
         "Kurze Stellen, die du für Claude spielst; Claude spielt dieselben Eingaben später noch einmal, um neue Versionen zu testen. Dein Spiel wartet so lange.",
         "Lugares cortos para jugar para Claude, que repite después las mismas pulsaciones para probar versiones nuevas. Tu partida espera mientras tanto.",
         "Brevi tratti da giocare per Claude, che poi ripete gli stessi tasti per provare le nuove versioni. Intanto la tua partita aspetta."},

        // ---- quick saves and critical moments
        {"Choose one to go back to it or to delete it. The game's own saves stay as they are.", "Choisissez-en une pour y revenir ou l'effacer. Les sauvegardes du jeu restent telles quelles.", "Wähle einen, um dorthin zurückzukehren oder ihn zu löschen. Die Spielstände des Spiels bleiben, wie sie sind.",
         "Elige uno para volver a él o borrarlo. Las partidas guardadas del juego se quedan como están.", "Scegline uno per tornarci o cancellarlo. I salvataggi del gioco restano come sono."},
        {"Delete This Save?", "Effacer cette sauvegarde ?", "Diesen Stand löschen?", "¿Borrar este guardado?", "Cancellare questo salvataggio?"},
        {"%1. This cannot be undone. The game's own saves stay as they are.", "%1. C'est irréversible. Les sauvegardes du jeu restent telles quelles.", "%1. Das lässt sich nicht rückgängig machen. Die Spielstände des Spiels bleiben, wie sie sind.",
         "%1. Esto no se puede deshacer. Las partidas guardadas del juego se quedan como están.", "%1. Non si può annullare. I salvataggi del gioco restano come sono."},
        {"Delete All", "Tout effacer", "Alle löschen", "Borrar todos", "Cancella tutti"},
        {"All quick saves in this list. Asks once more.", "Toutes les sauvegardes rapides de cette liste. Une confirmation sera demandée.", "Alle Schnellspeicherstände in dieser Liste. Fragt noch einmal nach.", "Todos los guardados rápidos de esta lista. Se pedirá confirmación.", "Tutti i salvataggi rapidi di questo elenco. Verrà chiesta conferma."},
        {"Delete All?", "Tout effacer ?", "Alle löschen?", "¿Borrar todos?", "Cancellare tutti?"},
        {"%1 quick saves. This cannot be undone. The game's own saves stay as they are.", "%1 sauvegardes rapides. C'est irréversible. Les sauvegardes du jeu restent telles quelles.", "%1 Schnellspeicherstände. Das lässt sich nicht rückgängig machen. Die Spielstände des Spiels bleiben, wie sie sind.",
         "%1 guardados rápidos. Esto no se puede deshacer. Las partidas guardadas del juego se quedan como están.", "%1 salvataggi rapidi. Non si può annullare. I salvataggi del gioco restano come sono."},
        {"New Quick Save", "Nouvelle sauvegarde rapide", "Neu schnell speichern", "Nuevo guardado rápido", "Nuovo salvataggio rapido"},
        {"Keeps this moment, as %1 does while you play. The oldest of five makes room.", "Garde ce moment, comme %1 pendant la partie. La plus ancienne des cinq laisse la place.", "Behält diesen Moment, wie %1 beim Spielen. Der älteste von fünf macht Platz.",
         "Conserva este momento, como %1 mientras juegas. El más antiguo de los cinco deja sitio.", "Conserva questo momento, come %1 mentre giochi. Il più vecchio dei cinque fa posto."},
        {"The newest.", "La plus récente.", "Der neueste.", "El más reciente.", "Il più recente."},
        {"Before the last load\n%1", "Avant le dernier chargement\n%1", "Vor dem letzten Laden\n%1", "Antes de la última carga\n%1", "Prima dell'ultimo caricamento\n%1"},
        {"What was there when you last loaded: for a wrong press.", "Ce qui était là à votre dernier chargement : en cas d'erreur de touche.", "Was da war, als du zuletzt geladen hast: falls du dich verdrückt hast.", "Lo que había cuando cargaste por última vez: por si pulsaste mal.", "Ciò che c'era quando hai caricato l'ultima volta: per un tasto sbagliato."},
        {"%1 kept. Never replaced or deleted by themselves.", "%1 en mémoire. Jamais remplacés ni effacés tout seuls.", "%1 behalten. Sie werden nie von selbst ersetzt oder gelöscht.", "%1 conservados. Nunca se sustituyen ni se borran solos.", "%1 conservati. Non vengono mai sostituiti o cancellati da soli."},
        {"A report only, it cannot be loaded: %1.", "Seulement un rapport, impossible à charger : %1.", "Nur ein Bericht, er kann nicht geladen werden: %1.", "Solo un informe, no se puede cargar: %1.", "Solo un rapporto, non si può caricare: %1."},
        {"None yet. While playing: %1.", "Aucun pour l'instant. Pendant la partie : %1.", "Noch keine. Beim Spielen: %1.", "Aún no hay. Mientras juegas: %1.", "Ancora nessuno. Mentre giochi: %1."},
        {"Critical Moment %1", "Moment critique %1", "Kritischer Moment %1", "Momento crítico %1", "Momento critico %1"},
        {"%1, %2, version %3. With it are kept: the pictures before it, the log, the settings and a copy of the game's own saves.",
         "%1, %2, version %3. Gardés avec lui : les images qui précèdent, le journal, les réglages et une copie des sauvegardes du jeu.",
         "%1, %2, Version %3. Dazu gehören: die Bilder davor, das Protokoll, die Einstellungen und eine Kopie der Spielstände des Spiels.",
         "%1, %2, versión %3. Con él se conservan: las imágenes anteriores, el registro, los ajustes y una copia de las partidas guardadas del juego.",
         "%1, %2, versione %3. Con esso si conservano: le immagini precedenti, il registro, le impostazioni e una copia dei salvataggi del gioco."},
        {"Delete moment %1?", "Effacer le moment %1 ?", "Moment %1 löschen?", "¿Borrar el momento %1?", "Cancellare il momento %1?"},
        {"This cannot be undone.", "C'est irréversible.", "Das lässt sich nicht rückgängig machen.", "Esto no se puede deshacer.", "Non si può annullare."},
        {"Deleted.", "Effacé.", "Gelöscht.", "Borrado.", "Cancellato."},
        {"It could not be deleted.", "Impossible de l'effacer.", "Es konnte nicht gelöscht werden.", "No se pudo borrar.", "Impossibile cancellarlo."},
        {"Cannot Be Loaded", "Chargement impossible", "Laden nicht möglich", "No se puede cargar", "Impossibile caricare"},
        {"The file is damaged, or was made by a version that keeps them differently.", "Le fichier est endommagé, ou vient d'une version qui les garde autrement.", "Die Datei ist beschädigt oder stammt von einer Version, die anders speichert.", "El archivo está dañado o lo hizo una versión que los guarda de otra forma.", "Il file è danneggiato, o viene da una versione che li conserva in modo diverso."},
        {"Load This Save?", "Charger cette sauvegarde ?", "Diesen Stand laden?", "¿Cargar este guardado?", "Caricare questo salvataggio?"},
        {"%1. The game goes back to that moment. What is now is kept as \"Before the last load\".", "%1. Le jeu revient à ce moment. Le moment présent est gardé sous « Avant le dernier chargement ».", "%1. Das Spiel kehrt zu diesem Moment zurück. Der jetzige bleibt als „Vor dem letzten Laden“ erhalten.",
         "%1. El juego vuelve a ese momento. El actual se conserva como «Antes de la última carga».", "%1. Il gioco torna a quel momento. Quello attuale si conserva come «Prima dell'ultimo caricamento»."},
        {"area %1, part %2", "zone %1, partie %2", "Gebiet %1, Teil %2", "zona %1, parte %2", "zona %1, parte %2"},
        {"no game yet", "pas encore de partie", "noch kein Spiel", "aún sin partida", "ancora nessuna partita"},

        // ---- the touch controls
        {"The icons show what a button does. ZL aims: hold it, aim with the left stick, and slide down to A to shoot.\n\nThe wheel at the top opens this menu. The eye beside it hides all the icons, and shows them again.",
         "Les icônes montrent ce que fait un bouton. ZL vise : maintenez-le, visez avec le stick gauche et glissez jusqu'à A pour tirer.\n\nLa roue en haut ouvre ce menu. L'œil à côté masque ou affiche toutes les icônes.",
         "Die Symbole zeigen, was eine Taste tut. Zielen: ZL halten, den linken Stick bewegen, zum Schießen zu A hinuntergleiten.\n\nDas Rad oben öffnet dieses Menü. Das Auge daneben blendet die Symbole aus oder ein.",
         "Los iconos muestran qué hace cada botón. ZL apunta: mantenlo, apunta con el stick izquierdo y desliza hasta A para disparar.\n\nLa rueda de arriba abre este menú. El ojo de al lado oculta o muestra todos los iconos.",
         "Le icone mostrano cosa fa un tasto. ZL mira: tienilo premuto, mira con la levetta sinistra e scorri fino ad A per tirare.\n\nLa ruota in alto apre questo menu. L'occhio accanto nasconde o mostra tutte le icone."},
        {"Show", "Afficher", "Anzeigen", "Mostrar", "Mostra"},
        {"Always", "Toujours", "Immer", "Siempre", "Sempre"},
        {"Auto: shown until you press a button on a controller; the eye brings them back. Always: also while you play with a controller. Off: nothing is shown, not even the eye.",
         "Auto : affichées jusqu'à ce que vous appuyiez sur un bouton de manette ; l'œil les ramène. Toujours : même avec une manette. Non : rien n'est affiché, pas même l'œil.",
         "Auto: sichtbar, bis du eine Taste am Controller drückst; das Auge holt sie zurück. Immer: auch beim Spielen mit Controller. Aus: Nichts wird gezeigt, auch nicht das Auge.",
         "Auto: se ven hasta que pulsas un botón de un mando; el ojo los recupera. Siempre: también mientras juegas con un mando. No: no se muestra nada, ni siquiera el ojo.",
         "Auto: visibili finché non premi un tasto di un controller; l'occhio li riporta. Sempre: anche mentre giochi con un controller. No: non si vede nulla, nemmeno l'occhio."},
        {"Sticks", "Sticks", "Sticks", "Sticks", "Levette"},
        {"Floating", "Flottants", "Frei", "Flotantes", "Mobili"},
        {"Fixed", "Fixes", "Fest", "Fijos", "Fisse"},
        {"Floating: a stick appears where your finger slides, on the left half for walking, on the right half for the camera. Fixed: both stay on the screen, in their places.",
         "Flottants : un stick apparaît là où glisse votre doigt, à gauche pour marcher, à droite pour la caméra. Fixes : les deux restent à l'écran, à leur place.",
         "Frei: Ein Stick erscheint, wo dein Finger gleitet, links zum Laufen, rechts für die Kamera. Fest: Beide bleiben an ihrem Platz auf dem Bildschirm.",
         "Flotantes: aparece un stick donde deslizas el dedo, en la mitad izquierda para andar y en la derecha para la cámara. Fijos: ambos se quedan en su sitio en la pantalla.",
         "Mobili: una levetta appare dove scorre il dito, a sinistra per camminare, a destra per la telecamera. Fisse: entrambe restano al loro posto sullo schermo."},
        {"Full D-Pad", "Croix complète", "Ganzes Steuerkreuz", "Cruz completa", "Croce completa"},
        {"On: all four directions stay on the screen. Off: only Up, and Left and Right while you aim.", "Oui : les quatre directions restent à l'écran. Non : seulement Haut, et Gauche et Droite quand vous visez.", "Ein: Alle vier Richtungen bleiben auf dem Bildschirm. Aus: nur Oben, und Links und Rechts beim Zielen.",
         "Sí: las cuatro direcciones se quedan en la pantalla. No: solo Arriba, e Izquierda y Derecha mientras apuntas.", "Sì: tutte e quattro le direzioni restano sullo schermo. No: solo Su, e Sinistra e Destra mentre miri."},
        {"Button Size", "Taille des boutons", "Tastengröße", "Tamaño de botones", "Dimensione tasti"},
        {"Small", "Petite", "Klein", "Pequeño", "Piccola"},
        {"Large", "Grande", "Groß", "Grande", "Grande"},
        {"The size of all buttons together. One by one: Edit Layout.", "La taille de tous les boutons ensemble. Un par un : Déplacer les boutons.", "Die Größe aller Tasten zusammen. Einzeln: Tasten verschieben.", "El tamaño de todos los botones a la vez. Uno por uno: Mover los botones.", "La dimensione di tutti i tasti insieme. Uno per uno: Sposta i tasti."},
        {"Vibration", "Vibrations", "Vibration", "Vibración", "Vibrazione"},
        {"A light tick when you press a button on the screen. Android's own setting for vibration on touch must be on too.", "Une légère vibration quand vous touchez un bouton à l'écran. Le réglage d'Android pour la vibration au toucher doit être activé aussi.", "Ein leichtes Ticken, wenn du eine Taste auf dem Bildschirm drückst. Androids eigene Einstellung für Vibration bei Berührung muss auch an sein.",
         "Un leve toque al pulsar un botón en la pantalla. El ajuste de Android para vibrar al tocar también debe estar activado.", "Un leggero tocco quando premi un tasto sullo schermo. Deve essere attiva anche l'impostazione di Android per la vibrazione al tocco."},
        {"Opacity", "Opacité", "Deckkraft", "Opacidad", "Opacità"},
        {"Low: more of the game is seen through the buttons.", "Faible : on voit mieux le jeu à travers les boutons.", "Niedrig: Man sieht durch die Tasten mehr vom Spiel.", "Baja: se ve más del juego a través de los botones.", "Bassa: attraverso i tasti si vede di più il gioco."},
        {"Edit Layout", "Déplacer les boutons", "Tasten verschieben", "Mover los botones", "Sposta i tasti"},
        {"Drag each button to where you want it, or tap it to make it smaller or larger. With Sticks on Fixed, the sticks too.", "Faites glisser chaque bouton où vous voulez, ou touchez-le pour changer sa taille. Avec des sticks fixes, les sticks aussi.", "Ziehe jede Taste dorthin, wo du sie willst, oder tippe sie an, um ihre Größe zu ändern. Mit festen Sticks auch die Sticks.",
         "Arrastra cada botón adonde quieras, o tócalo para cambiar su tamaño. Con los sticks fijos, también los sticks.", "Trascina ogni tasto dove vuoi, o toccalo per cambiarne la dimensione. Con le levette fisse, anche quelle."},
        {"Reset Layout", "Replacer les boutons", "Anordnung zurücksetzen", "Restablecer posiciones", "Ripristina posizioni"},
        {"All buttons back to their default places and sizes.", "Tous les boutons reprennent leur place et leur taille par défaut.", "Alle Tasten zurück an ihren Standardplatz und auf ihre Standardgröße.", "Todos los botones vuelven a su lugar y tamaño por defecto.", "Tutti i tasti tornano al posto e alla dimensione predefiniti."},
        {"Layout reset to default.", "Boutons remis en place.", "Anordnung zurückgesetzt.", "Posiciones restablecidas.", "Posizioni ripristinate."},
        {"Done", "Terminé", "Fertig", "Listo", "Fatto"},
        {"All back", "Tout replacer", "Zurücksetzen", "Restablecer", "Ripristina"},
        {"Size", "Taille", "Größe", "Tamaño", "Misura"},
        {"Drag an icon to move it. Tap one, then slide to size it.", "Faites glisser une icône pour la déplacer. Touchez-la, puis glissez pour sa taille.", "Ziehe ein Symbol, um es zu verschieben. Tippe es an und stelle dann die Größe ein.", "Arrastra un icono para moverlo. Tócalo y desliza para cambiar su tamaño.", "Trascina un'icona per spostarla. Toccala, poi scorri per la dimensione."},

        // ---- aiming by moving the device
        {"While the crosshair is on the screen, turn and tilt the device to move it. The stick goes on working beside it. Without a crosshair nothing moves.",
         "Quand le viseur est à l'écran, tournez et inclinez l'appareil pour le déplacer. Le stick fonctionne toujours en parallèle. Sans viseur, rien ne bouge.",
         "Solange das Fadenkreuz zu sehen ist, drehe und neige das Gerät, um es zu bewegen. Der Stick funktioniert daneben weiter. Ohne Fadenkreuz bewegt sich nichts.",
         "Mientras la mirilla está en la pantalla, gira e inclina el dispositivo para moverla. El stick sigue funcionando a la vez. Sin mirilla no se mueve nada.",
         "Mentre il mirino è sullo schermo, gira e inclina il dispositivo per muoverlo. La levetta continua a funzionare. Senza mirino non si muove nulla."},
        {"50%", "50%", "50%", "50%", "50%"}, {"100%", "100%", "100%", "100%", "100%"}, {"150%", "150%", "150%", "150%", "150%"}, {"200%", "200%", "200%", "200%", "200%"}, {"300%", "300%", "300%", "300%", "300%"},
        {"Horizontal Sensitivity", "Sensibilité horizontale", "Empfindlichkeit seitlich", "Sensibilidad horizontal", "Sensibilità orizzontale"},
        {"How far the crosshair goes when you turn the device left or right. 100%: as far as you turn it.", "La distance que parcourt le viseur quand vous tournez l'appareil à gauche ou à droite. 100% : autant que l'appareil.", "Wie weit das Fadenkreuz wandert, wenn du das Gerät nach links oder rechts drehst. 100%: so weit, wie du es drehst.",
         "Cuánto se mueve la mirilla al girar el dispositivo a izquierda o derecha. 100%: tanto como lo giras.", "Quanto si sposta il mirino quando giri il dispositivo a sinistra o a destra. 100%: quanto lo giri."},
        {"Vertical Sensitivity", "Sensibilité verticale", "Empfindlichkeit senkrecht", "Sensibilidad vertical", "Sensibilità verticale"},
        {"How far it goes when you tilt the device up or down. 100%: as far as you tilt it.", "La distance parcourue quand vous inclinez l'appareil vers le haut ou le bas. 100% : autant que l'appareil.", "Wie weit es wandert, wenn du das Gerät nach oben oder unten neigst. 100%: so weit, wie du es neigst.",
         "Cuánto se mueve al inclinar el dispositivo hacia arriba o abajo. 100%: tanto como lo inclinas.", "Quanto si sposta quando inclini il dispositivo in su o in giù. 100%: quanto lo inclini."},
        {"Invert Horizontal", "Inverser l'horizontale", "Seitlich umkehren", "Invertir horizontal", "Inverti orizzontale"},
        {"On: turning the device left moves the crosshair right.", "Oui : tourner l'appareil à gauche déplace le viseur à droite.", "Ein: Drehst du das Gerät nach links, geht das Fadenkreuz nach rechts.", "Sí: girar el dispositivo a la izquierda mueve la mirilla a la derecha.", "Sì: girando il dispositivo a sinistra, il mirino va a destra."},
        {"Invert Vertical", "Inverser la verticale", "Senkrecht umkehren", "Invertir vertical", "Inverti verticale"},
        {"On: tilting the device up moves the crosshair down.", "Oui : incliner l'appareil vers le haut déplace le viseur vers le bas.", "Ein: Neigst du das Gerät nach oben, geht das Fadenkreuz nach unten.", "Sí: inclinar el dispositivo hacia arriba mueve la mirilla hacia abajo.", "Sì: inclinando il dispositivo in su, il mirino va in giù."},

        {"Start", "Commencer", "Starten", "Empezar", "Inizia"},

        // ---- slow places
        {"Record Slowdowns", "Relever les ralentissements", "Ruckler aufzeichnen", "Registrar lentitud", "Registra rallentamenti"},
        {"On: when the game gets slow, the figures, your presses, some pictures and a start moment are kept. Your own saves are never touched.", "Oui : quand le jeu ralentit, les mesures, vos touches, quelques images et un moment de départ sont gardés. Vos sauvegardes ne sont jamais touchées.", "Ein: Wird das Spiel langsam, werden die Messwerte, deine Eingaben, einige Bilder und ein Startmoment behalten. Deine Spielstände bleiben unberührt.",
         "Sí: cuando el juego va lento, se conservan las medidas, lo que pulsas, algunas imágenes y un momento inicial. Tus partidas guardadas nunca se tocan.", "Sì: quando il gioco rallenta, si conservano i dati, i tasti premuti, alcune immagini e un momento iniziale. I tuoi salvataggi non vengono mai toccati."},
        {"(locked)", "(verrouillé)", "(gesperrt)", "(bloqueado)", "(bloccato)"},
        {"The game ended by itself: %1.", "Le jeu s'est arrêté tout seul : %1.", "Das Spiel hat sich von selbst beendet: %1.", "El juego se cerró solo: %1.", "Il gioco si è chiuso da solo: %1."},
        {"The game stood still.", "Le jeu s'est figé.", "Das Spiel stand still.", "El juego se quedó parado.", "Il gioco si è bloccato."},
        {"Slowest: %1 of %5. Slow for %2 s; longest frame %3 ms. %4", "Au plus lent : %1 sur %5. Lent pendant %2 s ; image la plus longue : %3 ms. %4", "Am langsamsten: %1 von %5. Langsam für %2 s; längstes Bild %3 ms. %4", "Lo más lento: %1 de %5. Lento durante %2 s; fotograma más largo: %3 ms. %4", "Il più lento: %1 su %5. Lento per %2 s; fotogramma più lungo: %3 ms. %4"},
        {"Once here.", "Une fois ici.", "Einmal hier.", "Una vez aquí.", "Una volta qui."},
        {"%1 times here.", "%1 fois ici.", "%1-mal hier.", "%1 veces aquí.", "%1 volte qui."},
        {"%1, version %2, %3. %4", "%1, version %2, %3. %4", "%1, Version %2, %3. %4", "%1, versión %2, %3. %4", "%1, versione %2, %3. %4"},
        {"Lock", "Verrouiller", "Sperren", "Bloquear", "Blocca"},
        {"Unlock", "Déverrouiller", "Entsperren", "Desbloquear", "Sblocca"},
        {"It may be deleted by itself when room is needed.", "Il pourra être effacé tout seul si la place manque.", "Sie darf von selbst gelöscht werden, wenn Platz gebraucht wird.", "Podrá borrarse solo cuando haga falta espacio.", "Potrà essere cancellato da solo quando serve spazio."},
        {"It is never deleted by itself.", "Il n'est jamais effacé tout seul.", "Sie wird nie von selbst gelöscht.", "Nunca se borra solo.", "Non viene mai cancellato da solo."},
        {"Delete It?", "L'effacer ?", "Löschen?", "¿Borrarlo?", "Cancellarlo?"},
        {"This cannot be undone. Your own saves are not touched.", "C'est irréversible. Vos sauvegardes ne sont pas touchées.", "Das lässt sich nicht rückgängig machen. Deine Spielstände bleiben unberührt.", "Esto no se puede deshacer. Tus partidas guardadas no se tocan.", "Non si può annullare. I tuoi salvataggi non vengono toccati."},
        {"Inside: %1 of 1 GB. No SD card: they stay inside.", "Mémoire interne : %1 sur 1 Go. Pas de carte SD : ils restent en interne.", "Intern: %1 von 1 GB. Keine SD-Karte: Sie bleiben intern.", "Memoria interna: %1 de 1 GB. Sin tarjeta SD: se quedan dentro.", "Memoria interna: %1 su 1 GB. Nessuna scheda SD: restano all'interno."},
        {"Inside: %1 of 1 GB. On the SD card: %2 of 4 GB. %3", "Mémoire interne : %1 sur 1 Go. Sur la carte SD : %2 sur 4 Go. %3", "Intern: %1 von 1 GB. Auf der SD-Karte: %2 von 4 GB. %3", "Memoria interna: %1 de 1 GB. En la tarjeta SD: %2 de 4 GB. %3", "Memoria interna: %1 su 1 GB. Sulla scheda SD: %2 su 4 GB. %3"},
        {"The card is full: new ones stay inside.", "La carte est pleine : les nouveaux restent en interne.", "Die Karte ist voll: Neue bleiben intern.", "La tarjeta está llena: los nuevos se quedan dentro.", "La scheda è piena: i nuovi restano all'interno."},
        {"The card could not be written: new ones stay inside.", "Écriture impossible sur la carte : les nouveaux restent en interne.", "Die Karte konnte nicht beschrieben werden: Neue bleiben intern.", "No se pudo escribir en la tarjeta: los nuevos se quedan dentro.", "Impossibile scrivere sulla scheda: i nuovi restano all'interno."},
        {"The card could not be used: new ones stay inside.", "La carte n'a pas pu être utilisée : les nouveaux restent en interne.", "Die Karte konnte nicht benutzt werden: Neue bleiben intern.", "No se pudo usar la tarjeta: los nuevos se quedan dentro.", "Impossibile usare la scheda: i nuovi restano all'interno."},
        {"This place is very slow. Stop here and keep it?", "Cet endroit est très lent. S'arrêter ici et le garder ?", "Diese Stelle ist sehr langsam. Hier anhalten und sie behalten?", "Este lugar va muy lento. ¿Parar aquí y conservarlo?", "Questo punto è molto lento. Fermarsi qui e conservarlo?"},

        // ---- Button Mapping
        {"Choose an action, then press the button for it.", "Choisissez une action, puis appuyez sur son bouton.", "Wähle eine Aktion und drücke dann die Taste dafür.", "Elige una acción y pulsa su botón.", "Scegli un'azione, poi premi il tasto."},
        {"All buttons back to their defaults.", "Tous les boutons reprennent leur fonction par défaut.", "Alle Tasten zurück auf Standard.", "Todos los botones vuelven a su función por defecto.", "Tutti i tasti tornano alla funzione predefinita."},
        {"Buttons reset to default.", "Boutons réinitialisés.", "Tasten zurückgesetzt.", "Botones restablecidos.", "Tasti ripristinati."},
        {"Used twice: this button also does: %1.", "Utilisé deux fois. Ce bouton fait aussi : %1.", "Doppelt belegt. Diese Taste tut auch: %1.", "Usado dos veces. Este botón también hace: %1.", "Usato due volte. Questo tasto fa anche: %1."},
        {"An action of the port, not of the game.", "Une action de cette version, pas du jeu.", "Eine Aktion dieser Version, nicht des Spiels.", "Una acción de esta versión, no del juego.", "Un'azione di questa versione, non del gioco."},
        {"(twice)  %1", "(double)  %1", "(doppelt)  %1", "(doble)  %1", "(doppio)  %1"},
        {"Press the button, or hold two or three together and let go.", "Appuyez sur le bouton, ou maintenez-en deux ou trois ensemble puis relâchez.", "Drücke die Taste, oder halte zwei oder drei zusammen und lass los.", "Pulsa el botón, o mantén dos o tres a la vez y suelta.", "Premi il tasto, o tienine premuti due o tre insieme e rilascia."},
        {"Press the button.", "Appuyez sur le bouton.", "Drücke die Taste.", "Pulsa el botón.", "Premi il tasto."},
        {"Now: %1", "Actuel : %1", "Jetzt: %1", "Ahora: %1", "Ora: %1"},
        {"By touch, or by Android's Back.", "Au toucher, ou avec Retour d'Android.", "Durch Berühren oder mit Androids Zurück.", "Tocando, o con Atrás de Android.", "Col tocco, o con Indietro di Android."},
        {"At most three buttons together.", "Trois boutons ensemble au maximum.", "Höchstens drei Tasten zusammen.", "Como máximo tres botones a la vez.", "Al massimo tre tasti insieme."},
        {"Already in Use", "Déjà utilisé", "Schon belegt", "Ya está en uso", "Già in uso"},
        {"%1 already does: %2.", "%1 fait déjà : %2.", "%1 tut schon: %2.", "%1 ya hace: %2.", "%1 fa già: %2."},
        {"Swap", "Échanger", "Tauschen", "Intercambiar", "Scambia"},
        {"%1 then gets %2.", "%1 reçoit alors %2.", "%1 bekommt dann %2.", "%1 recibe entonces %2.", "%1 riceve allora %2."},
        {"Use for Both", "Utiliser pour les deux", "Für beides nutzen", "Usar para ambas", "Usa per entrambi"},
        {"Every press then does both.", "Chaque appui fait alors les deux.", "Jeder Druck tut dann beides.", "Cada pulsación hace entonces las dos cosas.", "Ogni pressione fa allora entrambe le cose."},
        {"Note: pressing %1 first also does \"%2\" in the game.", "À noter : appuyer d'abord sur %1 fait aussi « %2 » dans le jeu.", "Hinweis: Drückst du zuerst %1, tut das im Spiel auch „%2“.", "Nota: pulsar primero %1 también hace «%2» en el juego.", "Nota: premere prima %1 fa anche «%2» nel gioco."},
        {"Action, yes", "Action, oui", "Aktion, ja", "Acción, sí", "Azione, sì"},
        {"Back, no", "Retour, non", "Zurück, nein", "Atrás, no", "Indietro, no"},
        {"Dive", "Roulade", "Rollen", "Esquivar", "Capriola"},
        {"Main menu", "Menu principal", "Hauptmenü", "Menú principal", "Menu principale"},
        {"Guard", "Garde", "Blocken", "Cubrirse", "Alza la guardia"},
        {"Guard, second button", "Garde, second bouton", "Blocken, zweite Taste", "Cubrirse, segundo botón", "Guardia, secondo tasto"},
        {"Gathering", "Magnétisme", "Fokus", "Magnetismo", "Concentrazione"},
        {"Reset camera, seek", "Centrer caméra, inspecter", "Kamera, Suchmodus", "Centrar vista, buscar", "Centra visuale, ricerca"},
        {"Command mode: up", "Mode tactique : haut", "Kommandomodus: oben", "Modo estratega: arriba", "Mod. comando: su"},
        {"Command mode: down", "Mode tactique : bas", "Kommandomodus: unten", "Modo estratega: abajo", "Mod. comando: giù"},
        {"Command mode: left", "Mode tactique : gauche", "Kommandomodus: links", "Modo estratega: izquierda", "Mod. comando: sinistra"},
        {"Command mode: right", "Mode tactique : droite", "Kommandomodus: rechts", "Modo estratega: derecha", "Mod. comando: destra"},
        {"The Wii's + button", "Bouton + de la Wii", "+-Taste der Wii", "Botón + de la Wii", "Tasto + della Wii"},
        {"The Wii's \u2212 button", "Bouton \u2212 de la Wii", "\u2212-Taste der Wii", "Botón \u2212 de la Wii", "Tasto \u2212 della Wii"},
        {"Quick Save", "Sauvegarde rapide", "Schnell speichern", "Guardado rápido", "Salvataggio rapido"},
        {"Quick Load", "Chargement rapide", "Schnell laden", "Carga rápida", "Caricamento rapido"},
        {"Critical Moment", "Moment critique", "Kritischer Moment", "Momento crítico", "Momento critico"},
        {"left stick pressed", "stick gauche enfoncé", "linker Stick gedrückt", "stick izquierdo pulsado", "levetta sinistra premuta"},
        {"right stick pressed", "stick droit enfoncé", "rechter Stick gedrückt", "stick derecho pulsado", "levetta destra premuta"},
        {"both sticks pressed", "les deux sticks enfoncés", "beide Sticks gedrückt", "ambos sticks pulsados", "entrambe le levette premute"},
        {"up", "haut", "oben", "arriba", "su"},
        {"down", "bas", "unten", "abajo", "giù"},
        {"left", "gauche", "links", "izquierda", "sinistra"},
        {"right", "droite", "rechts", "derecha", "destra"},

        // ---- short signs over the game
        {"The setting could not be saved: it lasts until the game is closed.", "Le réglage n'a pas pu être enregistré : il dure jusqu'à la fermeture du jeu.", "Die Einstellung konnte nicht gespeichert werden: Sie gilt, bis das Spiel geschlossen wird.", "No se pudo guardar el ajuste: dura hasta que se cierre el juego.", "Impossibile salvare l'impostazione: vale finché il gioco resta aperto."},
        {"The places could not be saved: they last until the game is closed.", "Les places n'ont pas pu être enregistrées : elles durent jusqu'à la fermeture du jeu.", "Die Plätze konnten nicht gespeichert werden: Sie gelten, bis das Spiel geschlossen wird.", "No se pudieron guardar las posiciones: duran hasta que se cierre el juego.", "Impossibile salvare le posizioni: valgono finché il gioco resta aperto."},
        {"Saved.", "Sauvegardé.", "Gespeichert.", "Guardado.", "Salvato."},
        {"Loading…", "Chargement…", "Laden…", "Cargando…", "Caricamento…"},
        {"Loaded. What was before is in the menu, under Quick Saves.", "Chargé. Ce qu'il y avait avant est dans le menu, sous Sauvegardes rapides.", "Geladen. Was vorher war, ist im Menü unter Schnellspeicher.", "Cargado. Lo que había antes está en el menú, en Guardados rápidos.", "Caricato. Ciò che c'era prima è nel menu, in Salvataggi rapidi."},
        {"There is no quick save yet.", "Il n'y a pas encore de sauvegarde rapide.", "Es gibt noch keinen Schnellspeicherstand.", "Aún no hay ningún guardado rápido.", "Non c'è ancora nessun salvataggio rapido."},
        {"One moment: the last one is not finished yet.", "Un instant : la précédente n'est pas encore terminée.", "Einen Moment: Der letzte Vorgang ist noch nicht fertig.", "Un momento: lo anterior aún no ha terminado.", "Un momento: l'operazione precedente non è ancora finita."},
        {"Not saved: one moment, please.", "Non sauvegardé : un instant, s'il vous plaît.", "Nicht gespeichert: Einen Moment bitte.", "No guardado: un momento, por favor.", "Non salvato: un momento, per favore."},
        {"Not loaded: one moment, please.", "Non chargé : un instant, s'il vous plaît.", "Nicht geladen: Einen Moment bitte.", "No cargado: un momento, por favor.", "Non caricato: un momento, per favore."},
        {"Not saved: the folder could not be made.", "Non sauvegardé : le dossier n'a pas pu être créé.", "Nicht gespeichert: Der Ordner konnte nicht angelegt werden.", "No guardado: no se pudo crear la carpeta.", "Non salvato: impossibile creare la cartella."},
        {"Not saved: less than 200 MB free on the device.", "Non sauvegardé : moins de 200 Mo libres sur l'appareil.", "Nicht gespeichert: weniger als 200 MB frei auf dem Gerät.", "No guardado: menos de 200 MB libres en el dispositivo.", "Non salvato: meno di 200 MB liberi sul dispositivo."},
        {"Not saved: less than 300 MB free on the device.", "Non sauvegardé : moins de 300 Mo libres sur l'appareil.", "Nicht gespeichert: weniger als 300 MB frei auf dem Gerät.", "No guardado: menos de 300 MB libres en el dispositivo.", "Non salvato: meno di 300 MB liberi sul dispositivo."},
        {"Not saved: it could not be put in its place.", "Non sauvegardé : le fichier n'a pas pu être mis à sa place.", "Nicht gespeichert: Die Datei konnte nicht an ihren Platz.", "No guardado: no se pudo poner en su sitio.", "Non salvato: impossibile metterlo al suo posto."},
        {"Not loaded: no room to keep the present state first.", "Non chargé : pas de place pour garder d'abord l'état présent.", "Nicht geladen: kein Platz, um vorher den jetzigen Stand zu sichern.", "No cargado: no hay espacio para guardar antes el estado actual.", "Non caricato: non c'è spazio per conservare prima lo stato attuale."},
        {"Not saved: %1", "Non sauvegardé : %1", "Nicht gespeichert: %1", "No guardado: %1", "Non salvato: %1"},
        {"Not saved: %1.", "Non sauvegardé : %1.", "Nicht gespeichert: %1.", "No guardado: %1.", "Non salvato: %1."},
        {"Not loaded: %1.", "Non chargé : %1.", "Nicht geladen: %1.", "No cargado: %1.", "Non caricato: %1."},
        {"NOT kept: less than 500 MB free on the device. Make room, or delete an old one in the menu.", "NON gardé : moins de 500 Mo libres sur l'appareil. Faites de la place ou effacez-en un ancien dans le menu.", "NICHT behalten: weniger als 500 MB frei auf dem Gerät. Schaffe Platz oder lösche einen alten im Menü.", "NO conservado: menos de 500 MB libres en el dispositivo. Haz sitio o borra uno antiguo en el menú.", "NON conservato: meno di 500 MB liberi sul dispositivo. Fai spazio o cancellane uno vecchio nel menu."},
        {"Keeping this moment…", "Ce moment est en train d'être gardé…", "Dieser Moment wird behalten…", "Conservando este momento…", "Questo momento viene conservato…"},
        {"Moment %1 kept as a report only, it cannot be loaded: %2.", "Moment %1 gardé seulement comme rapport, impossible à charger : %2.", "Moment %1 nur als Bericht behalten, er kann nicht geladen werden: %2.", "Momento %1 conservado solo como informe, no se puede cargar: %2.", "Momento %1 conservato solo come rapporto, non si può caricare: %2."},
        {"Critical moment %1 kept.", "Moment critique %1 gardé.", "Kritischer Moment %1 behalten.", "Momento crítico %1 conservado.", "Momento critico %1 conservato."},
        {"Critical moment %1", "Moment critique %1", "Kritischer Moment %1", "Momento crítico %1", "Momento critico %1"},
        {"Report %1 saved.", "Rapport %1 enregistré.", "Bericht %1 gespeichert.", "Informe %1 guardado.", "Rapporto %1 salvato."},
        {"Report %1 saved, without pictures.", "Rapport %1 enregistré, sans images.", "Bericht %1 gespeichert, ohne Bilder.", "Informe %1 guardado, sin imágenes.", "Rapporto %1 salvato, senza immagini."},
        {"Report %1: saving the pictures…", "Rapport %1 : enregistrement des images…", "Bericht %1: Die Bilder werden gespeichert…", "Informe %1: guardando las imágenes…", "Rapporto %1: salvataggio delle immagini…"},
        {"%1 FPS   Game %2", "%1 FPS   Jeu %2", "%1 FPS   Spiel %2", "%1 FPS   Juego %2", "%1 FPS   Gioco %2"},
        {"   Battery %1%", "   Batterie %1%", "   Akku %1%", "   Batería %1%", "   Batteria %1%"},
        {"This device's graphics driver does not have all of Vulkan 1.3, which the game needs. The game closes now.\n(%1)", "Le pilote graphique de cet appareil n'a pas tout Vulkan 1.3, dont le jeu a besoin. Le jeu se ferme maintenant.\n(%1)", "Der Grafiktreiber dieses Geräts hat nicht alles von Vulkan 1.3, was das Spiel braucht. Das Spiel wird jetzt geschlossen.\n(%1)", "El controlador gráfico de este dispositivo no tiene todo Vulkan 1.3, que el juego necesita. El juego se cierra ahora.\n(%1)", "Il driver grafico di questo dispositivo non ha tutto Vulkan 1.3, che serve al gioco. Il gioco ora si chiude.\n(%1)"},
        {"The graphics did not start, after five tries. The game closes now: please start it again.\nIf that does not help, restart the device.", "L'affichage n'a pas démarré après cinq essais. Le jeu se ferme maintenant : relancez-le.\nSi cela n'aide pas, redémarrez l'appareil.", "Die Grafik ist nach fünf Versuchen nicht gestartet. Das Spiel wird jetzt geschlossen: Bitte starte es noch einmal.\nHilft das nicht, starte das Gerät neu.", "Los gráficos no arrancaron tras cinco intentos. El juego se cierra ahora: vuelve a iniciarlo.\nSi no ayuda, reinicia el dispositivo.", "La grafica non è partita dopo cinque tentativi. Il gioco ora si chiude: avvialo di nuovo.\nSe non basta, riavvia il dispositivo."},

        // ---- why a save did not work, from the game's program
        {"the file is not there", "le fichier n'est pas là", "Die Datei ist nicht da", "el archivo no está", "il file non c'è"},
        {"the file is damaged", "le fichier est endommagé", "Die Datei ist beschädigt", "el archivo está dañado", "il file è danneggiato"},
        {"the file is not complete", "le fichier est incomplet", "Die Datei ist unvollständig", "el archivo está incompleto", "il file è incompleto"},
        {"it was made by a version of this program that keeps them differently", "il vient d'une version qui les garde autrement", "Sie stammt von einer Version, die anders speichert", "lo hizo una versión que los guarda de otra forma", "viene da una versione che li conserva in modo diverso"},
        {"it was made by a version of this program that keeps the registers differently", "il vient d'une version qui les garde autrement", "Sie stammt von einer Version, die anders speichert", "lo hizo una versión que los guarda de otra forma", "viene da una versione che li conserva in modo diverso"},
        {"it could not be written (is there room?)", "l'écriture a échoué (y a-t-il de la place ?)", "Sie konnte nicht geschrieben werden (ist Platz da?)", "no se pudo escribir (¿hay espacio?)", "impossibile scriverlo (c'è spazio?)"},
        {"the file could not be put in its place", "le fichier n'a pas pu être mis à sa place", "Die Datei konnte nicht an ihren Platz", "no se pudo poner el archivo en su sitio", "impossibile mettere il file al suo posto"},
        {"the player saved or loaded", "une autre sauvegarde était en cours", "Es wurde gerade gespeichert oder geladen", "se estaba guardando o cargando", "era in corso un altro salvataggio"},
        {"the program was busy", "le programme était occupé", "Das Programm war beschäftigt", "el programa estaba ocupado", "il programma era occupato"},
        {"the disc is being read", "le jeu lit ses fichiers", "Das Spiel liest gerade seine Dateien", "el juego está leyendo sus archivos", "il gioco sta leggendo i suoi file"},
        {"the game is saving", "le jeu sauvegarde", "Das Spiel speichert gerade", "el juego está guardando", "il gioco sta salvando"},
        {"a picture is being made", "une image est en cours", "Es entsteht gerade ein Bild", "se está creando una imagen", "è in corso un'immagine"},
        {"one moment", "un instant", "Einen Moment", "un momento", "un momento"},
        {"not between two frames", "un instant", "Einen Moment", "un momento", "un momento"},
        {"the game is in a part that cannot be kept yet (%1)", "le jeu est à un endroit qui ne peut pas encore être gardé (%1)", "Das Spiel ist an einer Stelle, die noch nicht gesichert werden kann (%1)", "el juego está en una parte que aún no se puede guardar (%1)", "il gioco è in un punto che non si può ancora conservare (%1)"},
        // ---- why the game ended by itself
        {"the app failed", "l'application a échoué", "Die App hatte einen Fehler", "la aplicación falló", "l'app ha avuto un errore"},
        {"the game's program crashed", "le programme du jeu a planté", "Das Programm des Spiels ist abgestürzt", "el programa del juego falló", "il programma del gioco si è bloccato"},
        {"the app did not answer", "l'application ne répondait plus", "Die App antwortete nicht mehr", "la aplicación no respondía", "l'app non rispondeva"},
        {"Android needed the memory", "Android avait besoin de la mémoire", "Android brauchte den Speicher", "Android necesitaba la memoria", "Android aveva bisogno della memoria"},
        {"ended by signal %1", "arrêté par le signal %1", "durch Signal %1 beendet", "terminado por la señal %1", "chiuso dal segnale %1"},
        {"the game ended itself with %1", "le jeu s'est terminé avec %1", "Das Spiel endete mit %1", "el juego terminó con %1", "il gioco è terminato con %1"},
        // ---- the SD card
        {"Game Files", "Fichiers du jeu", "Spieldateien", "Archivos del juego", "File del gioco"},
        {"Device", "Appareil", "Gerät", "Dispositivo", "Dispositivo"},
        {"SD Card", "Carte SD", "SD-Karte", "Tarjeta SD", "Scheda SD"},
        {"Where the game's own files (5 GB) are. They are moved when you quit and start the game again; that can take ten minutes or more. Your saves always stay on the device.",
         "Où se trouvent les fichiers du jeu (5 Go). Ils sont déplacés quand vous quittez et relancez le jeu ; cela peut prendre dix minutes ou plus. Vos sauvegardes restent toujours sur l'appareil.",
         "Wo die Dateien des Spiels (5 GB) liegen. Sie werden verschoben, wenn du das Spiel beendest und neu startest; das kann zehn Minuten oder länger dauern. Deine Spielstände bleiben immer auf dem Gerät.",
         "Dónde están los archivos del juego (5 GB). Se mueven cuando sales del juego y lo inicias de nuevo; puede tardar diez minutos o más. Tus partidas guardadas siempre se quedan en el dispositivo.",
         "Dove si trovano i file del gioco (5 GB). Vengono spostati quando esci dal gioco e lo riavvii; possono volerci dieci minuti o più. I tuoi salvataggi restano sempre sul dispositivo."},
        {"The game's files are on the SD card. If you took it out, put it back in first.",
         "Les fichiers du jeu sont sur la carte SD. Si vous l'avez retirée, remettez-la d'abord.",
         "Die Dateien des Spiels liegen auf der SD-Karte. Falls du sie herausgenommen hast, stecke sie erst wieder ein.",
         "Los archivos del juego están en la tarjeta SD. Si la has sacado, vuelve a ponerla primero.",
         "I file del gioco sono sulla scheda SD. Se l'hai tolta, rimettila prima."},
        // ---- questions of the game's program
        {"Try again", "Réessayer", "Noch einmal", "Reintentar", "Riprova"},
        {"A game file is missing", "Un fichier du jeu manque", "Eine Spieldatei fehlt", "Falta un archivo del juego", "Manca un file del gioco"},
        {"This file of the game is missing or damaged:\n\n%1\n\nCopy the game's files to the device again. Your saves are not touched.",
         "Ce fichier du jeu manque ou est endommagé :\n\n%1\n\nCopiez à nouveau les fichiers du jeu sur l'appareil. Vos sauvegardes ne sont pas touchées.",
         "Diese Datei des Spiels fehlt oder ist beschädigt:\n\n%1\n\nKopiere die Dateien des Spiels noch einmal auf das Gerät. Deine Spielstände bleiben unberührt.",
         "Este archivo del juego falta o está dañado:\n\n%1\n\nCopia de nuevo los archivos del juego al dispositivo. Tus partidas guardadas no se tocan.",
         "Questo file del gioco manca o è danneggiato:\n\n%1\n\nCopia di nuovo i file del gioco sul dispositivo. I tuoi salvataggi non vengono toccati."},
        {"Storage full", "Stockage plein", "Speicher voll", "Almacenamiento lleno", "Memoria piena"},
        {"Storage problem", "Problème de stockage", "Speicherproblem", "Problema de almacenamiento", "Problema di memoria"},
        {"There is no room left on the storage, so the game cannot go on writing.\n\nFree some space, then press Try again. Your earlier saves are safe.",
         "Il n'y a plus de place, le jeu ne peut donc plus rien écrire.\n\nLibérez de l'espace, puis choisissez Réessayer. Vos sauvegardes précédentes sont intactes.",
         "Es ist kein Platz mehr frei, das Spiel kann nicht weiterschreiben.\n\nSchaffe etwas Platz und wähle dann Noch einmal. Deine früheren Spielstände sind sicher.",
         "No queda espacio, así que el juego no puede seguir escribiendo.\n\nLibera espacio y elige Reintentar. Tus partidas anteriores están a salvo.",
         "Non c'è più spazio, quindi il gioco non può continuare a scrivere.\n\nLibera un po' di spazio, poi scegli Riprova. I salvataggi precedenti sono al sicuro."},
        {"The game cannot write its data (%1).\n\nPress Try again. Your earlier saves are safe.",
         "Le jeu ne peut pas écrire ses données (%1).\n\nChoisissez Réessayer. Vos sauvegardes précédentes sont intactes.",
         "Das Spiel kann seine Daten nicht schreiben (%1).\n\nWähle Noch einmal. Deine früheren Spielstände sind sicher.",
         "El juego no puede escribir sus datos (%1).\n\nElige Reintentar. Tus partidas anteriores están a salvo.",
         "Il gioco non può scrivere i suoi dati (%1).\n\nScegli Riprova. I salvataggi precedenti sono al sicuro."},
    };
    private static final Map<String, String[]> TABLE = new HashMap<>();
    static {
        for (String[] a : ALL) {
            a[1] = a[1].replace(" :", "\u00a0:").replace(" ?", "\u00a0?").replace(" ;", "\u00a0;").replace("« ", "«\u00a0").replace(" »", "\u00a0»");     // no line may begin with these
            TABLE.put(a[0], a);
        }
    }
    static String[][] table() { return ALL; }
    private Words() {}
}
