#include "text.h"
#include <SDL3/SDL.h>
#include <string>
#include <unordered_map>

static bool italian;
static const std::unordered_map<std::string, const char *> IT = {
	{"Show the Vita", "Mostra la Vita"},
	{"Vita Screen - waiting for the Vita", "Vita Screen - aspetto la Vita"},
	{"The picture stopped: waiting for the Vita", "L'immagine si è fermata: aspetto la Vita"},
	{"The picture is back", "L'immagine è tornata"},
	{"Close the screen", "Chiudi lo schermo"},
	{"Record", "Registra"},
	{"Stop recording", "Ferma la registrazione"},
	{"Photo", "Foto"},
	{"Open the folder", "Apri la cartella"},
	{"Send files to the Vita", "Manda file alla Vita"},
	{"Get files from the Vita", "Prendi file dalla Vita"},
	{"Vita screen off", "Spegni schermo Vita"},
	{"Vita screen on", "Accendi schermo Vita"},
	{"Unlock the Vita", "Sblocca la Vita"},
	{"Restart the Vita", "Riavvia la Vita"},
	{"Sharp (960x544)", "Nitido (960x544)"},
	{"Smooth (864x488)", "Fluido (864x488)"},
	{"Light (480x272)", "Leggero (480x272)"},
	{"RTX (sharpness + HDR)", "RTX (nitidezza + HDR)"},
	{"Mute", "Muto"},
	{"2 players", "2 giocatori"},
	{"Always on top", "Sempre davanti"},
	{"Quit", "Esci"},
	{"Cancel", "Annulla"},
	{"Send", "Manda"},
	{"Get", "Prendi"},
	{"Restart", "Riavvia"},
	{"Restart the Vita?", "Riavviare la Vita?"},
	{"Folder on the Vita:", "Cartella sulla Vita:"},
	{"File or folder on the Vita:", "File o cartella sulla Vita:"},
	{"Ready", "Pronto"},
	{"One moment, still working...", "Un momento, sto ancora lavorando..."},
	{"Error: %s", "Errore: %s"},
	{"Controls: %s", "Comandi: %s"},
	{"Starting the Vita video...", "Accendo il video della Vita..."},
	{"The Vita is not there: plug in the cable and turn it on (wait 20 seconds after it starts).", "La Vita non c'è: attacca il cavo e accendila (aspetta 20 secondi dopo l'avvio)."},
	{"The video does not start. Restart the Vita and try again.", "Il video non parte. Riavvia la Vita e riprova."},
	{"No picture from the Vita: press Restart and try again", "Nessuna immagine dalla Vita: premi Riavvia e riprova"},
	{"The camera does not open: is another program using it?", "Il video non si apre: lo sta usando un altro programma?"},
	{"The screen window does not open", "La finestra dello schermo non si apre"},
	{"F11 full screen, F2 photo, F3 record, Esc closes. Arrows, X C S D, Q E, 1 3, Enter = buttons; mouse = touch.", "F11 schermo intero, F2 foto, F3 registra, Esc chiude. Frecce, X C S D, Q E, 1 3, Invio = tasti; mouse = tocco."},
	{"Vita screen off, the game goes on", "Schermo della Vita spento, il gioco continua"},
	{"Screen off, but the game stops: update vitacompanion", "Schermo spento, ma il gioco si ferma: aggiorna vitacompanion"},
	{"Vita screen on again", "Schermo della Vita riacceso"},
	{"Vita unlocked", "Vita sbloccata"},
	{"The Vita is restarting", "La Vita si riavvia"},
	{"Photo: %s", "Foto: %s"},
	{"Recording", "Sto registrando"},
	{"Recording saved: %s", "Registrazione salvata: %s"},
	{"The recording did not work", "La registrazione non è riuscita"},
	{"Recording needs ffmpeg: install it and try again", "Per registrare serve ffmpeg: installalo e riprova"},
	{"Sending %s", "Mando %s"},
	{"%d files sent to %s", "%d file mandati in %s"},
	{"Getting %s", "Prendo %s"},
	{"%d files saved in the captures folder", "%d file salvati nella cartella delle catture"},
	{"Vita not found on USB", "Vita non trovata sul cavo USB"},
	{"The Vita does not answer", "La Vita non risponde"},
};

void text_init(const char *forced)
{
	italian = forced && !SDL_strncasecmp(forced, "it", 2); // English unless asked
}

const char *tr(const char *english)
{
	if (!italian) return english;
	auto i = IT.find(english);
	return i == IT.end() ? english : i->second;
}
