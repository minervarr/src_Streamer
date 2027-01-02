#pragma once
// Every word the interfaces show, in English and Spanish, in ONE place, so the phone and the desktop say the same
// thing and a translation is never done twice. The interfaces draw; what they say comes from here.
//
//   ui::text(ui::Text::NavSearch)                 -> "Search" / "Buscar"
//   ui::fmt(ui::Text::SelectedN, 3)               -> "3 selected" / "3 seleccionados"
//   ui::count_kind("album", 2)                    -> "2 albums" / "2 álbumes"
//
// The language is the one i18n::init() chose (config.toml `language`, the OS, or the Android locale).

#include <string>

namespace ui {

// X(Name, English, Spanish). Templates use printf conversions (%d, %s); both languages use the same ones in the same order.
#define STREAMER_UI_TEXTS(X) \
  X(NavSearch, "Search", "Buscar") \
  X(NavLibrary, "Library", "Biblioteca") \
  X(NavDownloads, "Downloads", "Descargas") \
  X(NavSettings, "Settings", "Ajustes") \
  X(SearchHint, "Search artists, albums, songs\xE2\x80\xA6", "Busca artistas, \xC3\xA1lbumes, canciones\xE2\x80\xA6") \
  X(Filters, "Filters", "Filtros") \
  X(FiltersN, "Filters \xC2\xB7 %d", "Filtros \xC2\xB7 %d") \
  X(Clear, "Clear", "Limpiar") \
  X(ClearAll, "Clear all", "Limpiar todo") \
  X(Done, "Done", "Listo") \
  X(WaitingLabel, "Waiting", "En espera") \
  X(Overall, "Overall", "Total") \
  X(NowDownloading, "Now downloading", "Descargando ahora") \
  X(TrackNofM, "Track %d of %d", "Pista %d de %d") \
  X(TracksNofM, "%d of %d tracks", "%d de %d pistas") \
  X(OpenDetails, "Details", "Detalles") \
  X(ExitButton, "Exit", "Salir") \
  X(QuitTitle, "Quit Streamer?", "\xC2\xBFSalir de Streamer?") \
  X(QuitHint, "Press Enter to quit, Escape to stay.", "Pulsa Intro para salir, Escape para quedarte.") \
  X(QuitButton, "Quit", "Salir") \
  X(StayButton, "Stay", "Quedarse") \
  X(ShowResultsN, "Show %d results", "Mostrar %d resultados") \
  X(ResultsN, "%d results", "%d resultados") \
  X(TabAll, "All", "Todo") \
  X(TabAlbums, "Albums", "\xC3\x81lbumes") \
  X(TabTracks, "Tracks", "Pistas") \
  X(TabArtists, "Artists", "Artistas") \
  X(TabPlaylists, "Playlists", "Listas") \
  X(Recent, "Recent", "Recientes") \
  X(YouCanJustSayIt, "You can just say it", "Puedes decirlo tal cual") \
  X(NamesJustWork, "Names, accents and punctuation just work:", "Nombres, acentos y signos funcionan tal cual:") \
  X(UnderstoodAs, "Understood as", "Entendido como") \
  X(SortBy, "Sort by", "Ordenar por") \
  X(SelectAll, "Select all", "Seleccionar todo") \
  X(FilterLength, "Length", "Duraci\xC3\xB3n") \
  X(FilterYears, "Years", "A\xC3\xB1os") \
  X(FilterQuality, "Quality", "Calidad") \
  X(FilterContent, "Content", "Contenido") \
  X(FilterShow, "Show", "Mostrar") \
  X(FilterRegion, "Region", "Regi\xC3\xB3n") \
  X(OptAny, "Any", "Cualquiera") \
  X(OptUnder3, "Under 3 min", "Menos de 3 min") \
  X(Opt3to5, "3-5 min", "3-5 min") \
  X(Opt5to10, "5-10 min", "5-10 min") \
  X(OptOver10, "Over 10 min", "M\xC3\xA1s de 10 min") \
  X(Opt2020s, "2020s", "2020s") \
  X(Opt2010s, "2010s", "2010s") \
  X(Opt2000s, "2000s", "2000s") \
  X(Opt1990s, "1990s", "1990s") \
  X(OptOlder, "Older", "Anteriores") \
  X(OptHiRes, "Hi-Res", "Hi-Res") \
  X(OptClean, "Clean only", "Sin expl\xC3\xAD" "cito") \
  X(OptExplicit, "Explicit only", "Solo expl\xC3\xAD" "cito") \
  X(OptSmart, "Smart", "Inteligente") \
  X(OptRegionAuto, "Auto", "Auto") \
  X(OptRegionAll, "All", "Todas") \
  X(YourSelection, "Your selection", "Tu selecci\xC3\xB3n") \
  X(Selection, "Selection", "Selecci\xC3\xB3n") \
  X(SpaceToSelect, "Click rows or press Space to select", "Haz clic en filas o pulsa Espacio para seleccionar") \
  X(TapToSelect, "Tap rows to select", "Toca las filas para seleccionar") \
  X(SelectedN, "%d selected", "%d seleccionados") \
  X(Total, "Total", "Total") \
  X(QualityLabel, "Quality", "Calidad") \
  X(SaveTo, "Save to", "Guardar en") \
  X(DownloadBtn, "Download", "Descargar") \
  X(DownloadN, "Download %d", "Descargar %d") \
  X(ViewMore, "View", "Ver") \
  X(Downloading, "Downloading", "Descargando") \
  X(DownloadingNofM, "Downloading %d of %d", "Descargando %d de %d") \
  X(Waiting, "waiting", "en espera") \
  X(FinishedToday, "Finished today", "Terminadas hoy") \
  X(FailedLabel, "Failed", "Fall\xC3\xB3") \
  X(TapToOpenFolder, "Tap a finished item to open its folder", "Toca una terminada para abrir su carpeta") \
  X(ClearFinished, "Clear finished", "Limpiar terminadas") \
  X(Retry, "Retry", "Reintentar") \
  X(NothingDownloading, "Nothing is downloading", "No hay descargas en curso") \
  X(FilterLibrary, "Filter your library\xE2\x80\xA6", "Filtra tu biblioteca\xE2\x80\xA6") \
  X(Actions, "Actions", "Acciones") \
  X(OpenFolder, "Open folder", "Abrir carpeta") \
  X(PlayInDefaultApp, "Play in default app", "Reproducir en la app predeterminada") \
  X(CopyPath, "Copy path", "Copiar ruta") \
  X(ReDownload, "Re-download", "Descargar de nuevo") \
  X(RemoveFromLibrary, "Remove from library", "Quitar de la biblioteca") \
  X(ColTitle, "Title", "T\xC3\xADtulo") \
  X(ColArtist, "Artist", "Artista") \
  X(ColAlbum, "Album", "\xC3\x81lbum") \
  X(ColYear, "Year", "A\xC3\xB1o") \
  X(ColTime, "Time", "Tiempo") \
  X(ColQuality, "Quality", "Calidad") \
  X(ColSize, "Size", "Tama\xC3\xB1o") \
  X(ColDownloaded, "Downloaded", "Descargada") \
  X(SignInTitle, "Sign in with your Qobuz account", "Inicia sesi\xC3\xB3n con tu cuenta de Qobuz") \
  X(Email, "E-mail", "Correo") \
  X(Password, "Password", "Contrase\xC3\xB1" "a") \
  X(SignIn, "Sign in", "Iniciar sesi\xC3\xB3n") \
  X(SignInOnce, "You sign in once. Streamer remembers the session.", "Inicias sesi\xC3\xB3n una vez. Streamer recuerda la sesi\xC3\xB3n.") \
  X(ShortcutsHint, "Space select \xC2\xB7 Ctrl+A all \xC2\xB7 Enter download", "Espacio marca \xC2\xB7 Ctrl+A todo \xC2\xB7 Enter descarga") \
  X(ErrNoAccount, "No account configured. Sign in first.", "No hay cuenta configurada. Inicia sesi\xC3\xB3n primero.") \
  X(ErrTypeSomething, "Type an artist, album or song to search.", "Escribe un artista, \xC3\xA1lbum o canci\xC3\xB3n para buscar.") \
  X(ErrAddName, "Add a name to search for, e.g. an artist, album or song, along with the duration or year.", "A\xC3\xB1" "ade un nombre que buscar, por ejemplo un artista, \xC3\xA1lbum o canci\xC3\xB3n, junto con la duraci\xC3\xB3n o el a\xC3\xB1o.") \
  X(ExampleThreeMin, "3 min", "3 min") \
  X(ExampleMoreThanFive, "more than 5 minutes", "m\xC3\xA1s de 5 minutos") \
  X(ExampleSince2010, "since 2010", "desde 2010") \
  X(ExampleHires, "hires", "hires") \
  X(ExampleNoExplicit, "no explicit", "sin expl\xC3\xAD" "cito") \
  X(ExampleBetween, "between 3 and 5 min", "entre 3 y 5 min")

enum class Text {
#define X(name, en, es) name,
    STREAMER_UI_TEXTS(X)
#undef X
    Count_
};

const char* text(Text t);   // the active language
const char* text_in(Text t, bool spanish);

// text(t) with printf arguments (integers or C strings). A template with a conversion the arguments do not match is a bug.
std::string fmt(Text t, int a);
std::string fmt(Text t, int a, int b);

// "1 track" / "3 tracks", "2 albums" / "2 \xC3\xA1lbumes". type: track | album | artist | playlist.
std::string count_kind(const std::string& type, int n);

} // namespace ui
